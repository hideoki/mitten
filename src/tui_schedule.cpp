#include <format>
#include <utility>

#include "prompt_file.hpp"
#include "tui_app.hpp"

namespace mitten::tui {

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

void Tui::ScheduleEditor::describe() {
  // The time leads, so it stays on the first row when a long directory wraps.
  form.message = (at ? "Sends at " + schedule_time_label(*at) : std::string("No time set")) + " · " + target;
  if (pending && pending != at) form.message += " · Replaces the prompt pending for " + schedule_time_label(*pending);
}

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
  if (pending) {
    time = schedule_time_value(pending->at);
    text = pending->text;
  }
  auto& schedule = view.schedule_editor.emplace(std::string{}, std::move(time), std::move(text));
  schedule.target = std::format("To {} · {}", view.switcher_title(), session.cwd());
  if (pending) schedule.at = schedule.pending = pending->at;
  schedule.describe();
  view.schedule_editor->editor.set_hooks({
      .store =
          [this](const FormField& field, FormValue value) {
            auto& schedule = *active_view().schedule_editor;
            auto& editor = schedule.editor;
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
            // Keep the instant itself: rereading the shown local time could pick the other occurrence of a repeated
            // hour.
            schedule.at = *at;
            schedule.describe();
            editor.values().insert_or_assign(field.name, schedule_time_value(*at));
            return true;
          },
      .clear =
          [this](const FormField& field) {
            auto& schedule = *active_view().schedule_editor;
            schedule.editor.values().erase(field.name);
            if (field.name != ScheduleEditor::TIME_FIELD) return;
            schedule.at.reset();
            schedule.describe();
          },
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
  const auto at = view.schedule_editor->at;
  if (time == values.end() || !at || text == values.end() || blank_prompt(std::get<std::string>(text->second))) {
    editor.set_error("Enter a time and a prompt");
    return;
  }
  // The time can pass while the form is open.
  if (*at <= ScheduleClock::now()) {
    editor.set_error("Choose a time in the future");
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
  // A closed buffer cancels its schedule, whichever path closed it. The publications decide, because update() has
  // already erased the views of removed buffers.
  prompt_schedule_.cancel_if([&](const ScheduledPrompt& prompt) {
    const auto publication = publications.find(prompt.handle);
    return publication == publications.end() || publication->second.snapshot->catalog_only();
  });
  // Each entry is removed before it is submitted, so it is sent at most once. The executor checks that the live
  // session is still the same and idle in the same operation as the submission. Uncertain delivery follows the
  // ordinary prompt semantics and is never retried here.
  for (auto& prompt : prompt_schedule_.take_due(ScheduleClock::now())) {
    const auto found = views_.find(prompt.handle);
    if (found == views_.end()) continue;
    auto& view = found->second;
    const auto label = schedule_time_label(prompt.at);
    std::string reason;
    const bool sent = send_prompt(view, prompt.text, {}, IdleSubmission{prompt.session_id}, &reason);
    if (sent) {
      say(view, "Sent the prompt scheduled for " + label + ".");
    } else {
      say(view, std::format("The prompt scheduled for {} was not sent because {}. M-x schedule-prompt offers its text "
                            "again.",
                            label, reason.empty() ? "it was empty" : reason));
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
