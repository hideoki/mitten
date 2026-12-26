#include "tui_harness.hpp"

#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <format>
#include <fstream>
#include <ftxui/dom/node.hpp>
#include <ftxui/screen/string.hpp>
#include <stdexcept>
#include <system_error>

namespace mitten::tui {
namespace {

using namespace std::chrono_literals;
using ftxui::Event;

constexpr int COLUMNS = 80;
constexpr int ROWS = 24;
constexpr auto WAIT_TIMEOUT = 10s;

}  // namespace

bool ScreenSnapshot::contains(std::string_view text) const {
  return std::ranges::any_of(lines, [&](const auto& line) { return line.contains(text); });
}

std::string ScreenSnapshot::numbered() const {
  std::string result;
  for (std::size_t row = 0; row < lines.size(); ++row) result += std::format("{:>2} | {}\n", row + 1, lines[row]);
  return result;
}

TuiHarness::TemporaryDirectory::TemporaryDirectory() {
  auto pattern = (std::filesystem::temp_directory_path() / "mitten-tui-XXXXXX").string();
  if (!mkdtemp(pattern.data())) throw std::system_error(errno, std::generic_category(), "mkdtemp");
  path = std::filesystem::canonical(pattern);
}

TuiHarness::TemporaryDirectory::~TemporaryDirectory() {
  std::error_code ignored;
  std::filesystem::remove_all(path, ignored);
}

TuiHarness::TuiHarness() : TuiHarness(Options{}) {}

TuiHarness::TuiHarness(const Options& options) {
  const auto config = directory() / "config";
  const auto workspace = directory() / "private-workspace";
  std::filesystem::create_directories(config);
  std::filesystem::create_directories(workspace);
  if (!options.keybindings.empty()) std::ofstream(config / "keybindings.yml") << options.keybindings;

  const AgentCommand command{{MITTEN_TEST_PYTHON, MITTEN_TEST_AGENT, "1", options.scenario}, {}, options.session};
  tui_.emplace(
      TuiEnvironment{.config_directory = config,
                     .state_directory = directory() / "state",
                     .terminal_size = [] { return ftxui::Dimensions{COLUMNS, ROWS}; }},
      command, [command] { return command; }, workspace.string(), std::string{}, std::string{}, options.settings,
      std::nullopt);
  component_ = tui_->component();
  tui_->start([this] {
    {
      std::lock_guard lock(mutex_);
      woken_ = true;
    }
    changed_.notify_one();
  });
}

TuiHarness::~TuiHarness() { tui_->stop(); }

ScreenSnapshot TuiHarness::draw() {
  ftxui::Screen screen(COLUMNS, ROWS);
  ftxui::Render(screen, component_->Render());
  ScreenSnapshot result{{}, screen.cursor().x, screen.cursor().y, false};
  for (int y = 0; y < ROWS; ++y) {
    std::string line;
    for (int x = 0; x < COLUMNS; ++x) {
      const auto& glyph = screen.CellAt(x, y).character;
      line += glyph;
      if (ftxui::string_width(glyph) == 2) ++x;
    }
    line.erase(line.find_last_not_of(' ') + 1);
    result.lines.push_back(std::move(line));
  }
  // With a single-line draft the header is four rows from the bottom. A running turn draws bold cells in it.
  bool active = false;
  for (int x = 0; x < COLUMNS; ++x) {
    const auto& cell = screen.CellAt(x, ROWS - 4);
    active |= cell.character == "─" && cell.bold;
  }
  result.idle_header = result.lines[ROWS - 4].contains("──") && !active;
  return result;
}

ScreenSnapshot TuiHarness::send(const Event& event) {
  component_->OnEvent(event);
  return draw();
}

ScreenSnapshot TuiHarness::type(std::string_view text) {
  for (const auto& glyph : ftxui::Utf8ToGlyphs(std::string(text))) {
    if (!glyph.empty()) component_->OnEvent(glyph == "\n" ? Event::CtrlJ : Event::Character(glyph));
  }
  return draw();
}

ScreenSnapshot TuiHarness::wait_screen(const std::function<bool(const ScreenSnapshot&)>& predicate,
                                       std::string_view description) {
  const auto deadline = std::chrono::steady_clock::now() + WAIT_TIMEOUT;
  while (true) {
    {
      // Clear the flag before applying updates, so that a later wake is not lost.
      std::lock_guard lock(mutex_);
      woken_ = false;
    }
    auto snapshot = send(Event::Custom);
    if (predicate(snapshot)) return snapshot;
    std::unique_lock lock(mutex_);
    // A pending wake satisfies the wait even after the deadline, so check the time as well.
    if (!changed_.wait_until(lock, deadline, [this] { return woken_; }) ||
        std::chrono::steady_clock::now() >= deadline) {
      throw std::runtime_error(std::format("Timed out waiting for {}\n{}", description, snapshot.numbered()));
    }
  }
}

ScreenSnapshot TuiHarness::wait_text(std::string_view text) {
  return wait_screen([&](const auto& screen) { return screen.contains(text); }, std::format("text '{}'", text));
}

ScreenSnapshot TuiHarness::begin_session() {
  wait_text("Tab scope");
  send(ENTER);
  return wait_screen(
      [](const auto& screen) {
        return screen.ready() && screen.contains("Type a prompt") && !screen.contains("Switch session");
      },
      "ready prompt");
}

}  // namespace mitten::tui
