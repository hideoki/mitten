#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <ftxui/component/event.hpp>
#include <functional>
#include <string>
#include <utility>

#include "tui_harness.hpp"

namespace mitten::tui {
namespace {

using ftxui::Event;

const auto META_P = Event::Special("\x1bp");
const auto META_V = Event::Special("\x1bv");
const auto META_X = Event::Special("\x1bx");
const auto META_GREATER = Event::Special("\x1b>");
constexpr std::string_view LAST_LINE = "scroll-marker-059";
constexpr std::string_view SCROLLED = "M-> follow new output";

// Fills the transcript with a reply longer than two pages and leaves a draft with the cursor inside it.
ScreenSnapshot fill_transcript(TuiHarness& tui) {
  tui.begin_session();
  std::string prompt = "scroll fixture\n";
  for (int line = 0; line < 60; ++line) prompt += std::format("\n- scroll-marker-{:03}", line);
  tui.type(prompt);
  tui.send(ENTER);
  tui.wait_screen([](const auto& screen) { return screen.ready() && screen.contains(LAST_LINE); }, "completed reply");
  tui.type("kept draft");
  tui.send(Event::CtrlA);
  return tui.send(Event::CtrlF);
}

testing::AssertionResult shows_page(const ScreenSnapshot& screen, bool at_bottom,
                                    std::string_view draft = "kept draft") {
  if (screen.contains(draft) && screen.contains(LAST_LINE) == at_bottom && screen.contains(SCROLLED) != at_bottom)
    return testing::AssertionSuccess();
  return testing::AssertionFailure() << (at_bottom ? "Expected the last page\n" : "Expected an earlier page\n")
                                     << screen.numbered();
}

// Starts from the last page with "kept draft" in the prompt. `page_up` sends the configured key sequence.
void expect_paging_in_search_and_information_view(TuiHarness& tui, const std::function<ScreenSnapshot()>& page_up) {
  tui.send(Event::CtrlS);
  const auto search = tui.type("scroll-marker-05");
  EXPECT_TRUE(search.contains("Forward transcript search · scroll-marker-05")) << search.numbered();
  const auto paged = page_up();
  EXPECT_TRUE(paged.contains("Forward transcript search · scroll-marker-05")) << paged.numbered();
  EXPECT_FALSE(paged.contains(LAST_LINE)) << paged.numbered();
  const auto cancelled = tui.send(Event::CtrlG);
  EXPECT_TRUE(shows_page(cancelled, true));
  EXPECT_FALSE(cancelled.contains("transcript search")) << cancelled.numbered();

  tui.send(META_X);
  tui.type("build-info");
  const auto information = tui.send(ENTER);
  EXPECT_TRUE(information.contains("Build info") && information.contains(LAST_LINE)) << information.numbered();
  const auto above = page_up();
  EXPECT_TRUE(above.contains("Build info") && !above.contains(LAST_LINE)) << above.numbered();
}

TEST(TuiApp, PagesTranscriptWhileThePromptSearchAndInformationViewKeepTheirState) {
  TuiHarness tui;
  const auto bottom = fill_transcript(tui);
  ASSERT_TRUE(shows_page(bottom, true));

  const auto page_up = [&] { return tui.send(META_P); };
  const auto up = page_up();
  EXPECT_TRUE(shows_page(up, false));
  EXPECT_EQ(up.cursor_x, bottom.cursor_x);
  EXPECT_EQ(up.cursor_y, bottom.cursor_y);
  EXPECT_TRUE(shows_page(tui.send(META_V), true));
  EXPECT_TRUE(shows_page(tui.send(META_P), false));
  EXPECT_TRUE(shows_page(tui.send(Event::CtrlV), true));
  tui.send(META_P);
  EXPECT_TRUE(shows_page(tui.send(META_GREATER), true));
  expect_paging_in_search_and_information_view(tui, page_up);
}

TEST(TuiApp, PagesTranscriptWithBindingsFromTheConfigurationDirectory) {
  TuiHarness tui({.keybindings = R"(bindings: {"M-p u": transcript-page-up, "M-v": transcript-page-up, "C-v": ""})"});
  const auto bottom = fill_transcript(tui);

  const auto page_up = [&] {
    tui.send(META_P);
    return tui.type("u");
  };
  const auto up = page_up();
  EXPECT_TRUE(shows_page(up, false));
  EXPECT_EQ(up.cursor_x, bottom.cursor_x);
  // An unbound C-v leaves the viewport where it is.
  tui.send(Event::CtrlV);
  EXPECT_TRUE(shows_page(tui.type("X"), false, "kXept draft"));
  tui.send(Event::Backspace);
  EXPECT_TRUE(shows_page(tui.send(META_GREATER), true));
  EXPECT_TRUE(shows_page(tui.send(META_V), false));
  EXPECT_TRUE(shows_page(tui.send(META_GREATER), true));
  expect_paging_in_search_and_information_view(tui, page_up);
}

TEST(TuiApp, RunsBindingArgumentsWithoutOpeningThePalette) {
  AppSettings settings;
  settings.launchers.emplace("git", ExternalOpener{.command = {"sh", "-c", "exit 7"}, .terminal = false});
  TuiHarness tui({.keybindings = R"(
bindings:
  "C-x g": launcher git
  "F2": launcher gi
  "F3": launcher
  "F4": attach release notes.md
  "F5": snippet code review
)",
                  .settings = std::move(settings)});
  std::ofstream(tui.directory() / "private-workspace" / "release notes.md") << "notes";
  std::filesystem::create_directories(tui.directory() / "config" / "prompts");
  tui.begin_session();
  tui.type("kept draft");

  tui.send(Event::CtrlX);
  const auto launched = tui.type("g");
  EXPECT_FALSE(launched.contains("M-x launcher")) << launched.numbered();
  EXPECT_TRUE(tui.wait_text("External opener failed (exit 7)").contains("kept draft"));
  // A direct name must match exactly, even when the palette would offer a completion.
  const auto missing = tui.send(Event::F2);
  EXPECT_TRUE(missing.contains("Launcher 'gi' was not found")) << missing.numbered();
  const auto palette = tui.send(Event::F3);
  EXPECT_TRUE(palette.contains("M-x launcher")) << palette.numbered();
  // Bindings stay inactive while the palette owns input.
  tui.send(Event::F4);
  const auto closed = tui.send(Event::Escape);
  EXPECT_FALSE(closed.contains("Queued")) << closed.numbered();
  const auto attached = tui.send(Event::F4);
  EXPECT_TRUE(attached.contains("Queued release notes.md")) << attached.numbered();

  const auto unknown = tui.send(Event::F5);
  EXPECT_TRUE(unknown.contains("Prompt snippet 'code review' was not found")) << unknown.numbered();
  std::ofstream(tui.directory() / "config" / "prompts" / "code review.md") << " with snippet";
  const auto inserted = tui.send(Event::F5);
  EXPECT_TRUE(inserted.contains("kept draft with snippet")) << inserted.numbered();

  tui.send(META_X);
  tui.type("help");
  tui.send(ENTER);
  tui.send(Event::End);
  bool listed = false;
  for (int page = 0; page < 10 && !listed; ++page) listed = tui.send(Event::PageUp).contains("Run launcher git");
  EXPECT_TRUE(listed);
}

TEST(TuiApp, BindingArgumentsWaitForPendingInteractions) {
  TuiHarness tui({.scenario = "permission", .keybindings = R"(bindings: {"F4": attach missing.md})"});
  tui.begin_session();
  tui.type("request");
  tui.send(ENTER);
  tui.wait_text("Review fixture operation");
  // Running the command would report either the missing file or that the agent is not ready.
  const auto ignored = tui.send(Event::F4);
  EXPECT_FALSE(ignored.contains("missing.md") || ignored.contains("attach a file")) << ignored.numbered();
}

TEST(TuiApp, DirectoryFormNamesItsTaskAndNextStep) {
  for (const auto& [key, action] :
       {std::pair{ENTER, "[ Open session ]"}, std::pair{Event::Character('e'), "[ Continue to session options ]"}}) {
    TuiHarness tui({.scenario = "setup"});
    tui.wait_text("Saved without directory");
    tui.send(Event::ArrowDown);
    const auto form = tui.send(key);
    EXPECT_TRUE(form.contains("Directory for saved session") && form.contains(action)) << form.numbered();
  }
}

TEST(TuiApp, ShowsTheSettingsLoadingStatusOnce) {
  constexpr std::string_view STATUS = "Loading session settings";
  // A nonfatal diagnostic replaces the session pane with the transcript while the request is still pending.
  for (const auto& [scenario, marker] :
       {std::pair{"setup", STATUS}, std::pair{"setup-diagnostic", std::string_view("Agent connection")}}) {
    TuiHarness tui({.scenario = scenario, .session = {.agent_settings = {{"model", std::string("second")}}}});
    tui.wait_text("Tab scope");
    tui.send(ENTER);
    const auto loading = tui.wait_text(marker);
    EXPECT_EQ(std::ranges::count_if(loading.lines, [&](const auto& line) { return line.contains(STATUS); }), 1)
        << scenario << '\n'
        << loading.numbered();
  }
}

TEST(TuiApp, SettingShortcutsAcceptOptionsWithoutACategory) {
  TuiHarness tui({.scenario = "setup"});
  const auto ready = tui.begin_session();
  EXPECT_TRUE(ready.contains("First model") && ready.contains("First mode")) << ready.numbered();
  tui.send(Event::CtrlC);
  const auto picker = tui.type("p");
  EXPECT_TRUE(picker.contains("Second model")) << picker.numbered();
  tui.send(Event::Escape);
  tui.send(Event::CtrlC);
  tui.type("m");
  tui.wait_text("Fixture setting: mode");
}

TEST(TuiApp, DebugSnapshotOmitsPromptsAndPathsAndKeepsTheDraft) {
  TuiHarness tui;
  tui.begin_session();
  tui.type("private prompt text");
  tui.send(ENTER);
  tui.wait_text("Fixture reply: private prompt text");
  tui.type("unsent secret");
  tui.send(META_X);
  tui.type("debug-info");
  tui.send(ENTER);
  const auto top = tui.wait_text("Active connection");
  for (const auto* text : {"Debug snapshot", "Peak RSS", "Active buffer", "ACP v1"})
    EXPECT_TRUE(top.contains(text)) << text << '\n' << top.numbered();
  const auto bottom = tui.send(Event::PageDown);
  EXPECT_TRUE(bottom.contains("outgoing RPCs")) << bottom.numbered();
  for (const auto& page : {top, bottom}) {
    for (const auto* secret : {"private prompt text", "unsent secret", "private-workspace"})
      EXPECT_FALSE(page.contains(secret)) << secret << '\n' << page.numbered();
  }
  const auto restored = tui.send(Event::CtrlG);
  EXPECT_TRUE(restored.contains("unsent secret")) << restored.numbered();
}

}  // namespace
}  // namespace mitten::tui
