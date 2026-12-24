#include <signal.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <ftxui/component/component.hpp>
#include <ftxui/component/loop.hpp>
#include <iostream>
#include <ranges>
#include <thread>
#include <tuple>
#include <utility>

#include "tui_app.hpp"

namespace mitten::tui {

using namespace ftxui;

namespace {

class EditorScreen {
public:
  explicit EditorScreen(std::string_view frame) {
    presented_ = tcgetattr(STDIN_FILENO, &original_terminal_) == 0 && install_handlers();
    if (presented_) {
      visible_ = true;
      std::cout << "\x1b[?1049h\x1b[H" << frame << "\x1b[H";
    }
    std::cout << "\x1b[?2026l" << std::flush;
  }

  ~EditorScreen() {
    // After a job-control stop the editor can change screens or modes again.
    restore_terminal(presented_);
    for (std::size_t index = 0; index < installed_; ++index)
      sigaction(SIGNALS[index], &previous_[index], nullptr);
  }

  EditorScreen(const EditorScreen&) = delete;
  EditorScreen& operator=(const EditorScreen&) = delete;

private:
  static constexpr std::array SIGNALS{SIGTERM, SIGHUP, SIGTSTP};
  static inline std::array<struct sigaction, SIGNALS.size()> previous_{};
  static inline termios original_terminal_{};
  static inline std::atomic_bool visible_ = false;
  static_assert(std::atomic_bool::is_always_lock_free);
  std::size_t installed_ = 0;
  bool presented_ = false;

  static void restore_terminal(bool force = false) {
    if (!visible_.exchange(false, std::memory_order_relaxed) && !force) return;
    constexpr char restore[] = "\x1b[?2026l\x1b[?1049l\x1b[?25h";
    std::ignore = write(STDOUT_FILENO, restore, sizeof(restore) - 1);
    tcsetattr(STDIN_FILENO, TCSANOW, &original_terminal_);
  }

  static void signal(int number) {
    const int previous_errno = errno;
    // Give the shell back its screen before letting a stop or exit signal act.
    restore_terminal();
    for (std::size_t index = 0; index < SIGNALS.size(); ++index) {
      if (SIGNALS[index] != number) continue;
      if (sigaction(number, &previous_[index], nullptr) == 0) kill(getpid(), number);
      break;
    }
    errno = previous_errno;
  }

  bool install_handlers() {
    struct sigaction action{};
    action.sa_handler = signal;
    sigemptyset(&action.sa_mask);
    for (const int number : SIGNALS) sigaddset(&action.sa_mask, number);
    for (; installed_ < SIGNALS.size(); ++installed_) {
      const int number = SIGNALS[installed_];
      if (sigaction(number, nullptr, &previous_[installed_]) != 0) return false;
      if (previous_[installed_].sa_handler != SIG_IGN && sigaction(number, &action, nullptr) != 0) return false;
    }
    return true;
  }
};

}  // namespace

Tui::Tui(TuiEnvironment environment, AgentCommand command, LoadAgentCommand load_command, std::string cwd,
         std::string resume_id, std::string protocol_log_path, AppSettings settings,
         std::optional<std::vector<std::string>> startup_roots, std::string startup_prompt)
    : config_directory_(std::move(environment.config_directory)),
      terminal_size_(std::move(environment.terminal_size)),
      load_command_(std::move(load_command)),
      command_(std::move(command)),
      settings_(std::move(settings)),
      startup_cwd_(cwd),
      start_in_switcher_(resume_id.empty() && startup_prompt.empty()),
      startup_roots_(start_in_switcher_ ? startup_roots : std::nullopt),
      startup_submission_(startup_prompt.empty() ? std::nullopt : std::optional<StartupSubmission>{{0, resume_id}}),
      manager_(command_, std::move(cwd), std::move(resume_id), std::move(protocol_log_path), settings_.acp_version == 2,
               {}, std::move(startup_roots)) {
  auto initial = manager_.snapshot();
  active_handle_ = start_in_switcher_ ? 0 : initial->target().handle;
  if (startup_submission_) {
    startup_submission_->handle = active_handle_;
    draft_ = std::move(startup_prompt);
    cursor_ = static_cast<int>(draft_.size());
  }
  auto& startup_view = views_.try_emplace(0, settings_.transcript_detail_level).first->second;
  startup_view.snapshot = std::make_shared<SessionSnapshot>(startup_cwd_);
  if (active_handle_)
    views_.try_emplace(active_handle_, settings_.transcript_detail_level).first->second.snapshot = std::move(initial);
  active_view().visited = ++visit_sequence_;
  if (const auto& directory = environment.state_directory) {
    prompt_archive_.emplace(*directory, [this] { wake_ui(); });
  } else if (settings_.prompt_history) {
    binding_notice_ = directory.error();
  }
  if (config_directory_) {
    auto bindings = load_keybindings(*config_directory_);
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

Component Tui::component() {
  return CatchEvent(Renderer(input_, [this] { return render(); }),
                    [this](Event event) { return handle_event(std::move(event)); });
}

void Tui::start(std::function<void()> wake) {
  wake_ = std::move(wake);
  manager_.subscribe([this] { wake_ui(); });
  manager_.start(terminal_auth_available(command_), start_in_switcher_);
  if (start_in_switcher_) show_buffers(false);
}

int Tui::run() {
  {
    Loop loop(&screen_, component());
    start([this] { screen_.PostEvent(Event::Custom); });
    std::atomic_bool display_tick_pending = false;
    std::jthread timer([this, &display_tick_pending](std::stop_token stop) {
      using Clock = std::chrono::steady_clock;
      auto display_at = Clock::now() + SEPARATOR_INTERVAL;
      auto clock_at = Clock::now() + CLOCK_REFRESH_INTERVAL;
      Clock::time_point last_prefix_hint;
      const auto hint_pending = [&](Clock::time_point at) { return at != Clock::time_point{} && at != last_prefix_hint; };
      while (!stop.stop_requested()) {
        const auto hint_at = prefix_hint_at_.load();
        std::this_thread::sleep_until(hint_pending(hint_at) ? std::min(hint_at, display_at) : display_at);
        if (stop.stop_requested()) break;
        const auto now = Clock::now();
        const auto pending_hint = prefix_hint_at_.load();
        if (hint_pending(pending_hint) && pending_hint <= now) {
          last_prefix_hint = pending_hint;
          wake_ui();
        }
        // Wake the UI until it takes the due prompt and moves the due time.
        if (schedule_due_at_.load() <= std::chrono::system_clock::now()) wake_ui();
        if (clock_at <= now) {
          clock_at = now + CLOCK_REFRESH_INTERVAL;
          if (tick_clock_) wake_ui();
        }
        if (display_at <= now) {
          display_at = now + SEPARATOR_INTERVAL;
          if (tick_display_ && !display_tick_pending.exchange(true)) {
            // Wake the loop without invalidating FTXUI's frame.
            screen_.Post([] {});
          }
        }
      }
    });
    while (!loop.HasQuitted()) {
      loop.RunOnceBlocking();
      if (loop.HasQuitted()) break;
      const auto& timing = active_session().turn_timing();
      tick_display_ = !activity_box_.IsEmpty() || (!echo_box_.IsEmpty() && timing && !timing->finished_at) ||
                      std::ranges::any_of(spinners_, [](const auto& spinner) { return !spinner.box.IsEmpty(); });
      tick_clock_ = information_view_ && information_view_->kind == InformationView::Kind::Quota;
      if (display_tick_pending.exchange(false)) draw_prompt_updates();
    }
  }
  return stop();
}

int Tui::stop() {
  close_palette();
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
  if (!external_terminal_) wake_();
}

void Tui::with_external_terminal(const Closure& command, ExternalScreen mode) {
  std::string frame;
  if (mode == ExternalScreen::KeepVisible) {
    const auto [columns, lines] = terminal_size_();
    Screen preview(columns, lines);
    Render(preview, render());
    frame = preview.ToString();
  }
  tick_display_ = false;
  external_terminal_ = true;
  manager_.subscribe({});
  if (mode == ExternalScreen::KeepVisible) {
    // Batch FTXUI's screen switch with the frozen frame on terminals that
    // support synchronized output. Terminal modes are restored before the editor starts.
    std::cout << "\x1b[?2026h" << std::flush;
    screen_.WithRestoredIO([&] {
      const EditorScreen visible(frame);
      command();
    })();
  } else {
    screen_.WithRestoredIO(command)();
  }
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

void Tui::choose_permission(std::optional<std::size_t> index) {
  if (const auto sequence = active_session().permission_sequence()) {
    auto result = manager_.choose_permission(active_session().target(), *sequence, index);
    if (!result) say(std::move(result.error()));
  }
}

std::expected<void, std::string> Tui::answer_elicitation(FormAction action, std::optional<acp::FormValues> values) {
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

void Tui::say(std::string text) { say(active_view(), std::move(text)); }

void Tui::say(BufferView& view, std::string text) {
  if (!active_handle_ && &view == &active_view()) binding_notice_ = text;
  view.transcript.add(Message{Message::Role::System, std::move(text)});
  view.transcript.follow();
}

}  // namespace mitten::tui

namespace mitten {

int run_tui(AgentCommand command, LoadAgentCommand load_command, std::string cwd, std::string resume_id,
            std::string protocol_log_path, AppSettings settings,
            std::optional<std::vector<std::string>> startup_roots, std::string startup_prompt) {
  return tui::Tui({.config_directory = agent_config_directory(), .state_directory = prompt_state_directory()},
                  std::move(command), std::move(load_command), std::move(cwd), std::move(resume_id),
                  std::move(protocol_log_path), std::move(settings), std::move(startup_roots),
                  std::move(startup_prompt))
      .run();
}

}  // namespace mitten
