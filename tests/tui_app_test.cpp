#include <gtest/gtest.h>

#include <filesystem>
#include <format>
#include <fstream>
#include <ftxui/component/event.hpp>
#include <functional>
#include <string>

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

TuiHarness::Options vi_options(std::string keybindings = {}, std::string scenario = "message") {
  AppSettings settings;
  settings.vi_mode = true;
  return {.scenario = std::move(scenario), .keybindings = std::move(keybindings), .settings = std::move(settings)};
}

TEST(TuiApp, EditsAndSendsThePromptInViMode) {
  TuiHarness tui(vi_options());
  EXPECT_TRUE(tui.begin_session().contains("INSERT"));
  tui.type("one two?");
  const auto normal = tui.send(Event::Escape);
  EXPECT_TRUE(normal.contains("NORMAL")) << normal.numbered();
  tui.type("b");
  // Unbound keys, `?` and `@` do not insert text or open an Insert mode view.
  tui.type("@");
  const auto pending = tui.type("\"_d");
  EXPECT_TRUE(pending.contains("NORMAL \"_d") && pending.contains("one two?")) << pending.numbered();
  const auto deleted = tui.type("b");
  EXPECT_TRUE(deleted.contains("two?") && !deleted.contains("one")) << deleted.numbered();
  const auto visual = tui.type("v");
  EXPECT_TRUE(visual.contains("VISUAL") && visual.contains("two?")) << visual.numbered();
  // Enter does not send a selection.
  EXPECT_TRUE(tui.send(ENTER).contains("VISUAL"));
  tui.send(Event::Escape);
  tui.send(ENTER);
  const auto sent = tui.wait_screen([](const auto& screen) { return screen.ready(); }, "completed reply");
  EXPECT_TRUE(sent.contains("INSERT")) << sent.numbered();

  tui.type("next");
  // Escape and k in quick succession arrive as one Meta key.
  EXPECT_TRUE(tui.send(Event::Special("\x1bk")).contains("two?"));
  EXPECT_TRUE(tui.type("j").contains("next"));
}

TEST(TuiApp, ScrollsAndSearchesTheConversationInViMode) {
  TuiHarness tui(vi_options());
  fill_transcript(tui);
  tui.send(Event::Escape);
  EXPECT_TRUE(shows_page(tui.send(Event::CtrlU), false));
  EXPECT_TRUE(shows_page(tui.send(Event::CtrlD), true));
  EXPECT_TRUE(shows_page(tui.type("gg"), false));
  EXPECT_TRUE(shows_page(tui.type("G"), true));

  const auto empty = tui.type("?");
  EXPECT_TRUE(empty.contains("Backward transcript search")) << empty.numbered();
  EXPECT_FALSE(tui.send(Event::Backspace).contains("transcript search"));
  tui.type("?marker-01");
  const auto found = tui.send(ENTER);
  EXPECT_TRUE(found.contains("?marker-01 · n next · N previous")) << found.numbered();
  EXPECT_TRUE(found.contains("scroll-marker-019")) << found.numbered();
  EXPECT_FALSE(found.contains(LAST_LINE)) << found.numbered();
  tui.type("nN");
  // Any other key keeps the position and acts as usual.
  const auto left = tui.type("x");
  EXPECT_TRUE(left.contains("NORMAL") && left.contains("scroll-marker-019")) << left.numbered();
  EXPECT_FALSE(left.contains("kept draft")) << left.numbered();
  EXPECT_TRUE(tui.type("n").contains("?marker-01 · n next"));
  EXPECT_TRUE(tui.send(Event::Escape).contains("NORMAL"));
}

TEST(TuiApp, RunsCommandsAndNavigatesViewsInViMode) {
  TuiHarness tui(vi_options());
  tui.begin_session();
  tui.send(Event::Escape);
  const auto line = tui.type(":ls");
  EXPECT_TRUE(line.contains(":ls") && line.contains("switch-session")) << line.numbered();
  EXPECT_FALSE(line.contains("M-x ls")) << line.numbered();
  const auto switcher = tui.send(ENTER);
  EXPECT_TRUE(switcher.contains("d close")) << switcher.numbered();
  tui.type("/");
  EXPECT_TRUE(tui.type("jq").contains("jq"));
  tui.send(Event::Escape);
  EXPECT_TRUE(tui.type("q").contains("NORMAL"));

  tui.type(":h");
  const auto help = tui.send(ENTER);
  EXPECT_TRUE(help.contains("Local commands")) << help.numbered();
  const auto bottom = tui.type("G");
  EXPECT_NE(bottom.lines, help.lines);
  EXPECT_EQ(tui.type("gg").lines, help.lines);
  EXPECT_NE(tui.type("j").lines, help.lines);
  EXPECT_EQ(tui.type("k").lines, help.lines);
  EXPECT_TRUE(tui.type("q").contains("NORMAL"));
  tui.type(":bd");
  EXPECT_TRUE(tui.send(Event::Special("\x1b\x1b")).contains("NORMAL"));
  tui.type(":");
  EXPECT_TRUE(tui.send(Event::Backspace).contains("NORMAL"));
}

TEST(TuiApp, PrefersCustomBindingsToViKeys) {
  TuiHarness tui(vi_options("bindings:\n  \"C-u\": help\n"));
  tui.begin_session();
  tui.send(Event::Escape);
  EXPECT_FALSE(tui.send(Event::CtrlU).contains("NORMAL"));
}

}  // namespace
}  // namespace mitten::tui
