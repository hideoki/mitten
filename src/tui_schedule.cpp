#include <format>
#include <utility>

#include "prompt_file.hpp"
#include "tui_app.hpp"

namespace mitten::tui {

namespace {

// The reason a due prompt cannot go through ordinary submission now, or nothing when it can.
std::optional<std::string_view> unsent_reason(const SessionSnapshot& session, const ScheduledPrompt& prompt,
                                              bool awaiting_user) {
  if (session.session_id() != prompt.session_id) return "this buffer now shows a different conversation";
  if (session.agent_stopped() || session.state() == State::Failed) return "the agent is disconnected";
  if (session.state() == State::Closed || session.state() == State::ClosingSession) return "the session is closed";
  if (awaiting_user || session.permission_sequence()) return "the session is waiting for your response";
  if (session.state() == State::Running || session.state() == State::Cancelling) return "the agent is busy";
  if (session.state() != State::Ready || !session.can_submit()) return "the session cannot accept a prompt";
  return std::nullopt;
}

}  // namespace

Tui::ScheduleEditor::ScheduleEditor(std::string message, std::optional<std::string> time,
                                    std::optional<std::string> text)
    : form{std::move(message),
           {
               {.name = std::string(TIME_FIELD),
                .title = "Time",
                .description =
                    "HH:MM for its next occurrence, or YYYY-MM-DD HH:MM, in local time. Seconds are optional.",
                .type = FormField::Type::Text,
                .required = true,
                .choices = {},
                .initial = std::move(time)},
               {.name = std::string(TEXT_FIELD),
                .title = "Prompt",
                .description = "Sent once as an ordinary prompt. C-j or Shift-Enter inserts a newline.",
                .type = FormField::Type::Text,
                .required = true,
                .choices = {},
                .initial = std::move(text),
                .multiline = true},
           }},
      editor(form) {}

void Tui::edit_schedule() {
  auto& view = active_view();
  const auto& session = active_session();
  if (!active_handle_ || session.session_id().empty()) {
    binding_notice_ = "Open a session before scheduling a prompt.";
    return;
  }
  const auto* pending = prompt_schedule_.find(active_handle_);
  std::optional<std::string> time;
  std::optional<std::string> text = view.unsent_schedule;
  auto message = std::format("Send to {} · {}", view.switcher_title(), session.cwd());
  if (pending) {
    time = schedule_time_value(pending->at);
    text = pending->text;
    message += std::format(" · Pending for {}", schedule_time_label(pending->at));
  }
  view.schedule_editor.emplace(std::move(message), std::move(time), std::move(text));
  view.schedule_editor->editor.set_hooks({
      .store =
          [this](const FormField& field, FormValue value) {
            auto& editor = active_view().schedule_editor->editor;
            if (field.name != ScheduleEditor::TIME_FIELD) {
              editor.values().insert_or_assign(field.name, std::move(value));
              return true;
            }
            // Show the resolved date before confirmation, so a bare time of day cannot be misread.
            const auto at = parse_schedule_time(std::get<std::string>(value), ScheduleClock::now());
            if (!at) {
              editor.set_error(at.error());
              return false;
            }
            editor.values().insert_or_assign(field.name, schedule_time_value(*at));
            return true;
          },
      .clear = {},
  });
}

void Tui::finish_schedule(FormEditor& editor, FormAction action) {
  auto& view = active_view();
  if (action != FormAction::Accept) {
    view.schedule_editor.reset();
    return;
  }
  const auto& values = editor.values();
  const auto time = values.find(ScheduleEditor::TIME_FIELD);
  const auto text = values.find(ScheduleEditor::TEXT_FIELD);
  if (time == values.end() || text == values.end() || blank_prompt(std::get<std::string>(text->second))) {
    editor.set_error("Enter a time and a prompt");
    return;
  }
  // The time can pass while the form is open.
  const auto at = parse_schedule_time(std::get<std::string>(time->second), ScheduleClock::now());
  if (!at) {
    editor.set_error(at.error());
    return;
  }
  const auto session_id = std::string(active_session().session_id());
  if (session_id.empty()) {
    editor.set_error("This buffer has no open session");
    return;
  }
  prompt_schedule_.set(
      {.handle = active_handle_, .session_id = session_id, .text = std::get<std::string>(text->second), .at = *at});
  view.unsent_schedule.reset();
  view.schedule_editor.reset();
  sync_schedule_timer();
  binding_notice_ = "Prompt scheduled for " + schedule_time_label(*at);
}

void Tui::cancel_schedule() {
  const auto cancelled = prompt_schedule_.cancel(active_handle_);
  sync_schedule_timer();
  binding_notice_ = cancelled ? "Cancelled the prompt scheduled for " + schedule_time_label(cancelled->at)
                              : "No prompt is scheduled for this session";
}

void Tui::run_scheduled_prompts(const std::map<SessionHandle, SessionManager::Publication>& publications) {
  if (prompt_schedule_.empty()) return;
  // A closed buffer cancels its schedule, whichever path closed it.
  for (const auto& [handle, view] : views_) {
    const auto publication = publications.find(handle);
    if (handle && (publication == publications.end() || publication->second.snapshot->catalog_only()))
      prompt_schedule_.cancel(handle);
  }
  // Each entry is removed before it is submitted, so it is sent at most once. Uncertain delivery follows the ordinary
  // prompt semantics and is never retried here.
  for (auto& prompt : prompt_schedule_.take_due(ScheduleClock::now())) {
    auto& view = views_.at(prompt.handle);
    const auto label = schedule_time_label(prompt.at);
    const bool awaiting_user = view.question() || view.url();
    bool sent = false;
    if (const auto reason = unsent_reason(*view.snapshot, prompt, awaiting_user)) {
      say(view, std::format("The prompt scheduled for {} was not sent because {}. M-x schedule-prompt offers its text "
                            "again.",
                            label, *reason));
    } else if (send_prompt(view, prompt.text, {})) {
      sent = true;
      say(view, "Sent the prompt scheduled for " + label + ".");
    } else {
      say(view, "The prompt scheduled for " + label + " was not sent. M-x schedule-prompt offers its text again.");
    }
    if (!sent) view.unsent_schedule = std::move(prompt.text);
    if (prompt.handle != active_handle_) {
      binding_notice_ =
          std::format("{} the scheduled prompt for {}", sent ? "Sent" : "Did not send", view.switcher_title());
    }
  }
  sync_schedule_timer();
}

void Tui::sync_schedule_timer() {
  schedule_due_at_ = prompt_schedule_.next().value_or(ScheduleClock::time_point::max());
}

}  // namespace mitten::tui
