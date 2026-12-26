#pragma once

#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <ftxui/component/component_base.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/screen/screen.hpp>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "tui_app.hpp"

namespace mitten::tui {

// The event for a terminal's Enter key. Event::Return is a line feed, which the prompt treats as C-j. Do not copy
// Event::CtrlM here: the initialization order of statics in different files is unspecified.
inline const auto ENTER = ftxui::Event::Special("\r");

// An immutable copy of one drawn frame. The names and matching rules follow Snapshot in pty_screen.py.
struct ScreenSnapshot {
  std::vector<std::string> lines;  // Without trailing spaces.
  int cursor_x;
  int cursor_y;
  bool idle_header;

  // Whether `text` appears on one row.
  bool contains(std::string_view text) const;
  // Whether Mitten shows the idle prompt header above a single-line draft.
  bool ready() const { return idle_header; }
  // The rows with their numbers, for failure messages.
  std::string numbered() const;
};

// Drives Tui through its FTXUI component on an 80x24 screen, without a terminal or an event loop. The agent is a real
// child process. It runs tools/tui_check_agent.py with the given scenario over ACP v1.
class TuiHarness {
public:
  struct Options {
    std::string scenario = "message";
    std::string keybindings{};  // The contents of keybindings.yml.
    AppSettings settings{};
    SessionOptions session{};
  };

  TuiHarness();
  explicit TuiHarness(const Options& options);
  ~TuiHarness();
  TuiHarness(const TuiHarness&) = delete;
  TuiHarness& operator=(const TuiHarness&) = delete;

  // Handles one event and returns the frame drawn after it. Local effects are visible in that frame. Effects of the
  // agent or a worker need wait_screen().
  ScreenSnapshot send(const ftxui::Event& event);
  // Sends each character of UTF-8 text as its own event. A newline is C-j, which does not submit.
  ScreenSnapshot type(std::string_view text);
  // Applies updates as they arrive until the predicate holds for the drawn frame, and returns that frame. Throws with
  // the description and the last frame after a timeout.
  ScreenSnapshot wait_screen(const std::function<bool(const ScreenSnapshot&)>& predicate, std::string_view description);
  ScreenSnapshot wait_text(std::string_view text);
  // Starts a session from the startup switcher and waits until it accepts a prompt.
  ScreenSnapshot begin_session();

  const std::filesystem::path& directory() const { return directory_.path; }

private:
  struct TemporaryDirectory {
    TemporaryDirectory();
    ~TemporaryDirectory();
    std::filesystem::path path;
  };

  ScreenSnapshot draw();

  TemporaryDirectory directory_;
  std::mutex mutex_;
  std::condition_variable changed_;
  bool woken_ = false;
  std::optional<Tui> tui_;
  ftxui::Component component_;
};

}  // namespace mitten::tui
