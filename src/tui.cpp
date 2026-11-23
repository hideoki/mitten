#include <algorithm>
#include <ftxui/component/component.hpp>
#include <ftxui/component/loop.hpp>
#include <ranges>
#include <thread>
#include <utility>

#include "tui_app.hpp"

namespace mitten::tui {

using namespace ftxui;

Tui::Tui(AgentCommand command, LoadAgentCommand load_command, std::string cwd, std::string resume_id,
         std::string protocol_log_path, AppSettings settings)
    : load_command_(std::move(load_command)),
      command_(std::move(command)),
      settings_(std::move(settings)),
      manager_(command_, std::move(cwd), resume_id, std::move(protocol_log_path), settings_.acp_version == 2),
      client_(manager_.snapshot()),
      restart_session_(resume_id.empty() ? std::nullopt : std::optional{std::move(resume_id)}) {
  if (const auto directory = agent_config_directory()) {
    auto bindings = load_keybindings(*directory);
    if (bindings) {
      keybindings_ = std::move(*bindings);
    } else {
      binding_notice_ = std::move(bindings.error());
    }
  }
  screen_.ForceHandleCtrlC(false);
  auto prompt_options = InputOption::Default();
  prompt_options.cursor_position = &cursor_;
  prompt_options.transform = [](InputState state) {
    if (state.is_placeholder) state.element |= dim;
    if (state.hovered && !state.focused) state.element |= underlined;
    return state.element;
  };
  input_ = Input(&draft_, "Type a prompt", std::move(prompt_options));

  auto palette_options = InputOption::Default();
  palette_options.cursor_position = &palette_cursor_;
  palette_options.multiline = false;
  palette_input_ = Input(&palette_query_, "Local command", std::move(palette_options));
}

int Tui::run() {
  manager_.subscribe([this] { wake_ui(); });
  manager_.start(terminal_auth_available(command_));
  auto component = Renderer(input_, [this] { return render(); });
  {
    Loop loop(&screen_, CatchEvent(component, [this](Event event) { return handle(std::move(event)); }));
    std::atomic_bool spinner_tick_pending = false;
    std::jthread status_timer([this, &spinner_tick_pending](std::stop_token stop) {
      while (!stop.stop_requested()) {
        std::this_thread::sleep_for(SPINNER_INTERVAL);
        if (!stop.stop_requested() && animate_status_ && !spinner_tick_pending.exchange(true)) {
          // Wake the loop without invalidating FTXUI's frame.
          screen_.Post([] {});
        }
      }
    });
    while (!loop.HasQuitted()) {
      loop.RunOnceBlocking();
      if (!loop.HasQuitted() && spinner_tick_pending.exchange(false)) draw_spinner();
    }
  }
  manager_.subscribe({});
  session_command<&acp_v1::Session::cancel>();
  manager_.shutdown();
  return manager_.snapshot()->state() == State::Failed ? 1 : 0;
}

void Tui::wake_ui() {
  if (!external_terminal_) screen_.PostEvent(Event::Custom);
}

void Tui::with_external_terminal(const Closure& command) {
  animate_status_ = false;
  external_terminal_ = true;
  manager_.subscribe({});
  screen_.WithRestoredIO(command)();
  external_terminal_ = false;
  manager_.subscribe([this] { wake_ui(); });
  update();
}

void Tui::restart_agent(std::string_view argument) {
  if (!argument.empty() && argument != "new") {
    say("Use M-x restart-agent to reopen the session, or M-x restart-agent new to start a new one.");
    return;
  }
  const auto state = client_->state();
  if (state != State::Ready && state != State::Closed && state != State::Failed &&
      state != State::AuthenticationRequired) {
    say("Wait until the agent is idle to restart it.");
    return;
  }
  if (state == State::Ready && argument.empty() && !client_->can_reopen_sessions()) {
    say("This agent does not support reopening sessions. Use M-x restart-agent new to start a new conversation.");
    return;
  }
  auto command = load_command_();
  if (!command) {
    say("Could not reload the agent preset: " + command.error());
    return;
  }

  const auto resume_id =
      argument == "new" ? std::string{} : restart_session_.value_or(std::string(client_->session_id()));
  const auto restarted = manager_.restart(client_->target(), *command, resume_id, terminal_auth_available(*command));
  if (!restarted) {
    say(restarted.error());
    return;
  }
  restart_session_ = *restarted;
  command_ = std::move(*command);
  permission_sequence_.reset();
  permission_choice_.reset();
  permission_top_ = 0;
  reveal_choice_ = false;
  elicitation_sequence_.reset();
  form_editor_.reset();
  url_review_ = {};
}

void Tui::update() {
  auto publication = manager_.read();
  if (publication.snapshot->revision() == client_->revision()) return;
  const bool generation_changed = publication.snapshot->target() != client_->target();
  const bool cancel_changed = publication.snapshot->can_cancel() != client_->can_cancel();
  client_ = std::move(publication.snapshot);
  if ((generation_changed || cancel_changed) && pending_key_ == TURN_CANCEL_PREFIX) pending_key_.clear();
  update_config_browser();
  git_branch_status_.set_directory(client_->cwd());
  if (auth_review_ && !client_->can_authenticate()) auth_review_.reset();
  const auto session_id = client_->session_id();
  const bool restarted = restart_session_ && !session_id.empty();
  const bool started_fresh = restarted && restart_session_->empty();
  if (restarted) restart_session_.reset();
  if (!restart_session_ && (started_fresh || active_session_ != session_id)) {
    if (!active_session_.empty()) welcome_.reset();
    active_session_ = session_id;
    transcript_ = Transcript{};
    tool_browser_.reset();
    link_browser_.reset();
    attachments_.clear();
  } else if (publication.reset_transcript) {
    transcript_ = Transcript{};
    tool_browser_.reset();
    link_browser_.reset();
  }
  const auto& deleted = publication.deleted_session;
  if (session_browser_ && session_browser_->deleting && client_->state() != State::DeletingSession) {
    if (deleted) {
      auto& browser = *session_browser_;
      std::erase_if(browser.entries, [&](const auto& entry) { return entry.session_id == *deleted; });
      browser.selected = std::clamp(browser.selected, 0, std::max(0, static_cast<int>(browser.entries.size()) - 1));
      browser.deleting = false;
    } else {
      session_browser_.reset();
    }
  }
  auto& page = publication.session_page;
  if (session_browser_ && session_browser_->waiting && client_->state() != State::ListingSessions) {
    if (page) {
      auto& browser = *session_browser_;
      for (auto& entry : page->sessions) {
        if (std::ranges::find(browser.entries, entry.session_id, &acp_v1::SessionInfo::session_id) ==
            browser.entries.end()) {
          browser.entries.push_back(std::move(entry));
        }
      }
      browser.next_cursor = std::move(page->next_cursor);
      browser.waiting = false;
    } else {
      session_browser_.reset();
    }
  }
  for (auto& event : publication.events) {
    transcript_.add(std::move(event));
  }
  update_welcome(std::move(publication.recent_sessions));
  const auto sequence = client_->permission_sequence();
  if (generation_changed || sequence != permission_sequence_) {
    permission_sequence_ = sequence;
    permission_choice_.reset();
    permission_top_ = 0;
    reveal_choice_ = false;
  }
  const auto elicitation_sequence = client_->elicitation_sequence();
  if (generation_changed || elicitation_sequence != elicitation_sequence_) {
    elicitation_sequence_ = elicitation_sequence;
    url_review_ = {};
    if (const auto* form = client_->form()) {
      form_editor_.emplace(*form);
    } else {
      form_editor_.reset();
    }
  }
}

void Tui::choose_permission(std::size_t index) {
  const auto sequence = client_->permission_sequence();
  auto reply = manager_.command(client_->target(), [=](acp_v1::Session& session) {
    if (!sequence || sequence != session.permission_sequence()) return false;
    session.choose_permission(index);
    return true;
  });
  if (!reply || !*reply) say("This permission request is no longer pending.");
}

std::expected<void, std::string> Tui::answer_elicitation(FormAction action, std::optional<acp_v1::FormValues> values) {
  const auto sequence = client_->elicitation_sequence();
  auto reply =
      manager_.command(client_->target(),
                       [sequence, action, values = std::move(values)](
                           acp_v1::Session& session) mutable -> std::expected<void, std::string> {
                         if (!sequence || sequence != session.elicitation_sequence()) {
                           return std::unexpected("This question is no longer pending.");
                         }
                         return values ? session.answer_form(action, std::move(*values)) : session.answer_url(action);
                       });
  if (!reply) return std::unexpected(std::move(reply.error()));
  return std::move(*reply);
}

void Tui::say(std::string text) {
  transcript_.add(Message{Message::Role::System, std::move(text)});
  transcript_.follow();
}

}  // namespace mitten::tui

namespace mitten {

int run_tui(AgentCommand command, LoadAgentCommand load_command, std::string cwd, std::string resume_id,
            std::string protocol_log_path, AppSettings settings) {
  return tui::Tui(std::move(command), std::move(load_command), std::move(cwd), std::move(resume_id),
                  std::move(protocol_log_path), std::move(settings))
      .run();
}

}  // namespace mitten
