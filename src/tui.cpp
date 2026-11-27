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
      startup_cwd_(cwd),
      manager_(command_, std::move(cwd), std::move(resume_id), std::move(protocol_log_path),
               settings_.acp_version == 2) {
  auto initial = manager_.snapshot();
  active_handle_ = initial->target().handle;
  auto& startup_view = views_.try_emplace(0, settings_.transcript_detail_level).first->second;
  startup_view.snapshot = std::make_shared<SessionSnapshot>(startup_cwd_);
  startup_view.welcome.emplace();
  views_.try_emplace(active_handle_, settings_.transcript_detail_level).first->second.snapshot = std::move(initial);
  active_view().welcome.emplace();
  active_view().visited = ++visit_sequence_;
  if (const auto directory = prompt_state_directory()) {
    prompt_archive_.emplace(*directory);
  } else if (settings_.prompt_history) {
    binding_notice_ = directory.error();
  }
  if (const auto directory = agent_config_directory()) {
    auto bindings = load_keybindings(*directory);
    if (bindings) {
      keybindings_ = std::move(*bindings);
    } else {
      binding_notice_ = std::move(bindings.error());
    }
  }
  screen_.ForceHandleCtrlC(false);
  input_ = Input(&draft_, "Type a prompt", text_input_options(cursor_, true));
  palette_input_ = Input(&palette_query_, &palette_placeholder_, text_input_options(palette_cursor_));
}

int Tui::run() {
  manager_.subscribe([this] { wake_ui(); });
  auto component = Renderer(input_, [this] { return render(); });
  {
    Loop loop(&screen_, CatchEvent(component, [this](Event event) { return handle(std::move(event)); }));
    manager_.start(terminal_auth_available(command_));
    std::atomic_bool spinner_tick_pending = false;
    std::jthread timer([this, &spinner_tick_pending](std::stop_token stop) {
      using Clock = std::chrono::steady_clock;
      auto spinner_at = Clock::now() + SPINNER_INTERVAL;
      Clock::time_point last_prefix_hint;
      const auto hint_pending = [&](Clock::time_point at) { return at != Clock::time_point{} && at != last_prefix_hint; };
      while (!stop.stop_requested()) {
        const auto hint_at = prefix_hint_at_.load();
        std::this_thread::sleep_until(hint_pending(hint_at) ? std::min(hint_at, spinner_at) : spinner_at);
        if (stop.stop_requested()) break;
        const auto now = Clock::now();
        const auto pending_hint = prefix_hint_at_.load();
        if (hint_pending(pending_hint) && pending_hint <= now) {
          last_prefix_hint = pending_hint;
          wake_ui();
        }
        if (spinner_at <= now) {
          spinner_at = now + SPINNER_INTERVAL;
          if (animate_spinner_ && !spinner_tick_pending.exchange(true)) {
            // Wake the loop without invalidating FTXUI's frame.
            screen_.Post([] {});
          }
        }
      }
    });
    while (!loop.HasQuitted()) {
      loop.RunOnceBlocking();
      if (!loop.HasQuitted() && spinner_tick_pending.exchange(false)) draw_spinner();
    }
  }
  manager_.subscribe({});
  for (const auto& [handle, publication] : manager_.read_all()) {
    if (publication.snapshot->can_cancel()) {
      manager_.cancel_turn(publication.snapshot->target());
    }
  }
  manager_.shutdown();
  const auto last = active_handle_ ? manager_.snapshot(active_handle_) : nullptr;
  return last && last->state() == State::Failed ? 1 : 0;
}

void Tui::wake_ui() {
  if (!external_terminal_) screen_.PostEvent(Event::Custom);
}

void Tui::with_external_terminal(const Closure& command) {
  animate_spinner_ = false;
  external_terminal_ = true;
  manager_.subscribe({});
  screen_.WithRestoredIO(command)();
  external_terminal_ = false;
  manager_.subscribe([this] { wake_ui(); });
  update();
}

void Tui::restart_agent(std::string_view argument) {
  const bool force = argument == "force" || argument == "force new";
  const bool fresh = argument == "new" || argument == "force new";
  if (!argument.empty() && !force && !fresh) {
    say("Use M-x restart-agent [force] [new].");
    return;
  }
  const auto mode = fresh ? SessionManager::RestartMode::NewSession : SessionManager::RestartMode::Reopen;
  if (force) {
    restart_confirmation_ = RestartConfirmation{active_session().target(), mode};
    return;
  }
  const auto state = active_session().state();
  if (!active_session().agent_stopped() && state != State::Ready && state != State::Closed &&
      state != State::Failed && state != State::AuthenticationRequired) {
    say("Wait until the agent is idle, or use M-x restart-agent force.");
    return;
  }
  if (state == State::Ready && argument.empty() && !active_session().can_reopen_sessions()) {
    say("This agent does not support reopening sessions. Use M-x restart-agent new to start a new conversation.");
    return;
  }
  perform_restart(active_session().target(), mode, false);
}

void Tui::perform_restart(SessionTarget target, SessionManager::RestartMode mode, bool force) {
  auto command = load_command_();
  if (!command) {
    say("Could not reload the agent preset: " + command.error());
    return;
  }

  const auto restarted = manager_.restart(target, *command, mode, terminal_auth_available(*command), force);
  if (!restarted) {
    say(restarted.error());
    return;
  }
  ++navigation_sequence_;
  if (*restarted != active_handle_) navigation_ = Navigation{*restarted, navigation_sequence_};
  command_ = std::move(*command);
}

void Tui::choose_permission(std::size_t index) {
  if (const auto sequence = active_session().permission_sequence()) {
    auto result = manager_.choose_permission(active_session().target(), *sequence, index);
    if (!result) say(std::move(result.error()));
  }
}

std::expected<void, std::string> Tui::answer_elicitation(FormAction action, std::optional<acp_v1::FormValues> values) {
  const auto& interaction = *interaction_view();
  const auto sequence = interaction.question_sequence();
  if (!sequence) return std::unexpected("This question is no longer pending.");
  return manager_.answer_elicitation(interaction.snapshot->target(), *sequence, action, std::move(values));
}

bool Tui::report_session_result(std::expected<bool, std::string> result) {
  if (result) return *result;
  say(std::move(result.error()));
  return false;
}

void Tui::say(std::string text) {
  active_view().welcome.reset();
  active_view().transcript.add(Message{Message::Role::System, std::move(text)});
  active_view().transcript.follow();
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
