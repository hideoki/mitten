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
      manager_(command_, std::move(cwd), resume_id, std::move(protocol_log_path), settings_.acp_version == 2),
      client_(manager_.snapshot()),
      restart_session_(resume_id.empty() ? std::nullopt : std::optional{std::move(resume_id)}) {
  active_handle_ = client_->target().handle;
  views_[0].snapshot = std::make_shared<SessionSnapshot>(startup_cwd_);
  views_[0].welcome.emplace();
  view_ = &views_[active_handle_];
  view_->snapshot = client_;
  view_->welcome.emplace();
  view_->visited = ++visit_sequence_;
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
  for (const auto& [handle, publication] : manager_.read_all()) {
    if (publication.snapshot->can_cancel()) {
      manager_.command(publication.snapshot->target(), [](auto& session) { session.cancel(); });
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
  ++navigation_sequence_;
  if (*restarted != active_handle_) navigation_ = Navigation{*restarted, navigation_sequence_};
  restart_session_ = resume_id;
  command_ = std::move(*command);
}

void Tui::update_session_browser(SessionManager::Publication& publication) {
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
  if (session_browser_ && session_browser_->waiting && !client_->catalog_pending()) {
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
}

void Tui::choose_permission(std::size_t index) {
  if (const auto sequence = client_->permission_sequence()) {
    auto result = manager_.choose_permission(client_->target(), *sequence, index);
    if (!result) say(std::move(result.error()));
  }
}

std::expected<void, std::string> Tui::answer_elicitation(FormAction action, std::optional<acp_v1::FormValues> values) {
  const auto sequence = client_->elicitation_sequence();
  if (!sequence) return std::unexpected("This question is no longer pending.");
  return manager_.answer_elicitation(client_->target(), *sequence, action, std::move(values));
}

void Tui::say(std::string text) {
  view_->welcome.reset();
  view_->transcript.add(Message{Message::Role::System, std::move(text)});
  view_->transcript.follow();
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
