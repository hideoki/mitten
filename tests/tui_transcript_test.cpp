#include "tui_transcript.hpp"

#include <gtest/gtest.h>

#include <ftxui/screen/cell.hpp>
#include <ftxui/screen/string.hpp>
#include <ftxui/screen/terminal.hpp>

namespace mitten::tui {
namespace {

using acp_v1::Message;
using acp_v1::ToolCall;
using Role = Message::Role;

ftxui::Screen screen_for(Transcript& transcript, int width, int height, bool working = false) {
  ftxui::Screen screen(width, height);
  ftxui::Render(screen, transcript.render(width, height, working));
  return screen;
}

std::string screen_text(const ftxui::Screen& screen) {
  std::string result;
  for (int y = 0; y < screen.dimy(); ++y) {
    for (int x = 0; x < screen.dimx(); ++x) {
      const auto& glyph = screen.CellAt(x, y).character;
      result += glyph.empty() ? " " : glyph;
      if (glyph.size() > 1 && ftxui::string_width(glyph) == 2) ++x;
    }
    result += '\n';
  }
  return result;
}

std::string draw(Transcript& transcript, int width, int height = 25) {
  return screen_text(screen_for(transcript, width, height));
}

TEST(Transcript, StreamingReplyMatchesACompleteReplyAcrossWrapBoundaries) {
  for (const int width : {1, 2, 3, 4, 8, 80}) {
    SCOPED_TRACE(width);
    Transcript streaming;
    std::string text;
    for (const std::string_view chunk : {"a", "b\n", "\t", "界", "\n\n", "e", "\xcc\x81", "\xe7", "\x95\x8c"}) {
      streaming.add(Message{.role = Role::Agent, .text = std::string(chunk), .append = true});
      text += chunk;
      Transcript complete;
      complete.add(Message{.role = Role::Agent, .text = text});
      EXPECT_EQ(draw(streaming, width), draw(complete, width));
    }
  }
}

Message reply(std::string id, std::string text, bool append = false) {
  return {.role = Role::Agent, .text = std::move(text), .append = append, .id = std::move(id), .upsert = true};
}

TEST(Transcript, FormatsHeadingsListsAndFencedCodeInAgentReplies) {
  Transcript transcript;
  transcript.add(reply("reply", "# Summary ###\n- First item\n  2. Second item\n"
                                "```cpp\n  #define VALUE 1\n- keep code literal\n```\nDone"));
  const auto screen = screen_for(transcript, 35, 10);
  const auto output = screen_text(screen);
  EXPECT_TRUE(screen.CellAt(2, 0).bold);
  EXPECT_NE(output.find("* Summary"), std::string::npos);
  EXPECT_NE(output.find("  • First item"), std::string::npos);
  EXPECT_NE(output.find("    2. Second item"), std::string::npos);
  EXPECT_NE(output.find("  cpp"), std::string::npos);
  EXPECT_NE(output.find("  │   #define VALUE 1"), std::string::npos);
  EXPECT_NE(output.find("  │ - keep code literal"), std::string::npos);
  EXPECT_NE(output.find("\n  Done"), std::string::npos);
  EXPECT_EQ(output.find("```"), std::string::npos);
}

TEST(Transcript, SelectsTheLastReplyLinkWhenTheViewportFollowsLaterActivity) {
  Transcript transcript;
  transcript.add(reply("reply", "# Files\n- [First](one.cpp)\n- [Last](two.cpp)"));
  transcript.add(ToolCall{.tool_call_id = "job", .title = "Build"});
  draw(transcript, 45, 1);
  const auto links = transcript.file_links();
  ASSERT_EQ(links.reply_count, 2);
  EXPECT_EQ(links.selected, 1);
  EXPECT_EQ(links.entries[links.reply_start + links.selected].path, "two.cpp");
}

TEST(Transcript, WrapsTableCellsAndStacksColumnsInNarrowTerminals) {
  Transcript transcript;
  transcript.add(reply("reply", "Name | Value\n---- | :---:\nMode | a-long-value\nEscape | a\\|b\n\nAfter table"));
  const auto wide = draw(transcript, 26);
  EXPECT_NE(wide.find("* Name        │ Value"), std::string::npos);
  EXPECT_NE(wide.find("  Mode        │ a-long-val"), std::string::npos);
  EXPECT_NE(wide.find("  Escape      │ a|b"), std::string::npos);
  EXPECT_NE(wide.find("  After table"), std::string::npos);
  EXPECT_EQ(wide.find("----"), std::string::npos);

  const auto narrow = draw(transcript, 10);
  EXPECT_NE(narrow.find("Name /"), std::string::npos);
  EXPECT_NE(narrow.find("Name: Mo"), std::string::npos);
  EXPECT_NE(narrow.find("Value: a"), std::string::npos);
  EXPECT_EQ(narrow.find("│"), std::string::npos);
}

TEST(Transcript, ReconsidersPartialMarkdownAndMatchesACompleteReplyDuringStreaming) {
  for (const int width : {8, 34}) {
    SCOPED_TRACE(width);
    Transcript streaming;
    std::string text;
    for (const std::string_view chunk : {"#", " Heading\n", "\nA | B\n--", "|--", "oops", "\nTake two\nA | B\n",
                                         "--|--", "\nrow | va", "lue\n\n~~", "~sh\n", "# literal\n~~", "~\nDone"}) {
      streaming.add(reply("reply", std::string(chunk), true));
      text += chunk;
      Transcript complete;
      complete.add(reply("reply", text));
      EXPECT_EQ(draw(streaming, width), draw(complete, width));
    }
    const auto output = draw(streaming, 34);
    EXPECT_NE(output.find("│ value"), std::string::npos);
    EXPECT_NE(output.find("│ # literal"), std::string::npos);
  }
}

TEST(Transcript, SearchesInBothDirectionsAndRestoresScrollWhenCancelled) {
  Transcript transcript;
  transcript.add(reply("reply", "Needle first\none\ntwo\nthree\nneedle last\nfour\nfive\nsix"));
  draw(transcript, 32, 1);
  transcript.scroll(-2);
  ASSERT_NE(draw(transcript, 32, 1).find("four"), std::string::npos);
  ASSERT_TRUE(transcript.start_search(true));
  transcript.edit_search("needle");
  const auto first = screen_for(transcript, 32, 1);
  EXPECT_NE(screen_text(first).find("Needle first"), std::string::npos);
  EXPECT_TRUE(first.CellAt(2, 0).inverted);
  EXPECT_TRUE(first.CellAt(7, 0).inverted);
  EXPECT_FALSE(first.CellAt(8, 0).inverted);

  transcript.repeat_search(true);
  EXPECT_NE(draw(transcript, 32, 1).find("needle last"), std::string::npos);
  transcript.repeat_search(false);
  EXPECT_NE(draw(transcript, 32, 1).find("Needle first"), std::string::npos);
  transcript.finish_search(false);
  EXPECT_NE(draw(transcript, 32, 1).find("four"), std::string::npos);
  ASSERT_TRUE(transcript.start_search(false));
  transcript.edit_search("needle");
  EXPECT_NE(draw(transcript, 32, 1).find("needle last"), std::string::npos);
  transcript.finish_search(true);
  EXPECT_NE(draw(transcript, 32, 1).find("needle last"), std::string::npos);
}

TEST(Transcript, SearchesExpandedDetailsAndUpdatesUnmatchedQueriesAsRepliesStream) {
  Transcript transcript;
  transcript.add(ToolCall{.tool_call_id = "job", .title = "Build", .raw_output = rpc::Raw{R"("hidden output")"}});
  draw(transcript, 45);
  ASSERT_TRUE(transcript.start_search(true));
  transcript.edit_search("hidden output");
  draw(transcript, 45);
  EXPECT_NE(transcript.search_hint().find("no match"), std::string::npos);
  transcript.finish_search(false);
  ASSERT_TRUE(transcript.toggle_details_at(0, 0));
  draw(transcript, 45);
  ASSERT_TRUE(transcript.start_search(true));
  transcript.edit_search("hidden output");
  draw(transcript, 45);
  EXPECT_EQ(transcript.search_hint().find("no match"), std::string::npos);

  transcript.edit_search("streamed");
  transcript.add(reply("reply", "strea"));
  draw(transcript, 45);
  EXPECT_NE(transcript.search_hint().find("no match"), std::string::npos);
  transcript.add(reply("reply", "med", true));
  draw(transcript, 45);
  EXPECT_EQ(transcript.search_hint().find("no match"), std::string::npos);
}

TEST(Transcript, ReflowsInterleavedRepliesAfterAppendsReplacementsAndResize) {
  Transcript streaming;
  streaming.add(reply("a", "First\nfirst"));
  streaming.add(reply("b", "Second\nsecond"));
  draw(streaming, 14);
  streaming.add(reply("b", " reply", true));
  streaming.add(reply("a", " reply", true));
  streaming.add(reply("a", " finished", true));

  Transcript complete;
  complete.add(reply("a", "First\nfirst reply finished"));
  complete.add(reply("b", "Second\nsecond reply"));
  EXPECT_EQ(draw(streaming, 14), draw(complete, 14));

  streaming.add(reply("a", " old", true));
  streaming.add(reply("a", "Replacement"));
  complete.add(reply("a", "Replacement"));
  EXPECT_EQ(draw(streaming, 14), draw(complete, 14));

  streaming.add(reply("b", " done", true));
  complete.add(reply("b", "Second\nsecond reply done"));
  EXPECT_EQ(draw(streaming, 9), draw(complete, 9));
}

TEST(Transcript, KeepsTheTerminalTailAtACompleteUtf8Character) {
  constexpr std::size_t LIMIT = 256 * 1024;
  const std::string filler(LIMIT - 3, 'x');
  Transcript transcript;
  const acp_v1::ActivityId id{acp_v1::ActivityKind::Terminal, "terminal"};
  transcript.add(acp_v1::ToolCall{
      .tool_call_id = id.id, .source = id.kind, .terminal_output = "a界" + filler});
  ASSERT_NE(transcript.tool(id), nullptr);
  EXPECT_EQ(transcript.tool(id)->terminal_output, "界" + filler);

  transcript.add(acp_v1::TerminalOutputChunk{id.id, "!"});
  EXPECT_EQ(transcript.tool(id)->terminal_output, filler + "!");
}

TEST(Transcript, GroupsConsecutiveThoughtsAndPreviewsOnlyTheLatestThought) {
  Transcript transcript;
  transcript.add(Message{.role = Role::Thought, .text = "First", .append = true, .id = "a"});
  transcript.add(Message{.role = Role::Thought, .text = " thought", .append = true, .id = "a"});
  ASSERT_NE(draw(transcript, 80).find("▸ Thinking(1)  First thought"), std::string::npos);

  transcript.add(Message{.role = Role::Thought, .text = "Second thought", .id = "b", .upsert = true});
  transcript.add(Message{.role = Role::Thought, .text = "Third thought", .id = "c", .upsert = true});
  transcript.add(reply("reply", "A reply"));
  transcript.add(Message{.role = Role::Thought, .text = "Separate thought"});
  const auto folded = draw(transcript, 80);
  EXPECT_NE(folded.find("▸ Thinking(3)  Third thought"), std::string::npos);
  EXPECT_NE(folded.find("▸ Thinking(1)  Separate thought"), std::string::npos);
  EXPECT_EQ(folded.find("First thought"), std::string::npos);
  EXPECT_EQ(folded.find("Second thought"), std::string::npos);

  ASSERT_TRUE(transcript.toggle_details_at(0, 0));
  transcript.add(Message{.role = Role::Thought, .text = "Updated second thought", .id = "b", .upsert = true});
  const auto expanded = draw(transcript, 80);
  const auto first = expanded.find("    • First thought");
  const auto second = expanded.find("    • Updated second thought");
  const auto third = expanded.find("    • Third thought");
  EXPECT_NE(expanded.find("▾ Thinking(3)"), std::string::npos);
  EXPECT_LT(first, second);
  EXPECT_LT(second, third);
  EXPECT_LT(third, expanded.find("* A reply"));
  EXPECT_NE(expanded.find("▸ Thinking(1)  Separate thought"), std::string::npos);
}

TEST(Transcript, FormatsCommandAndActivityStatusInSingleLineHeadings) {
  Transcript transcript;
  const auto execute = ToolCall{.tool_call_id = "execute",
                                .title = "Run tests",
                                .kind = "execute",
                                .status = "in_progress",
                                .raw_input = rpc::Raw{R"({"command":"ctest --output-on-failure"})"}};
  transcript.add(execute);
  EXPECT_NE(draw(transcript, 48).find("▸ Run ctest --output-on-failure  … running"), std::string::npos);

  auto completed = execute;
  completed.status = "completed";
  completed.raw_output = rpc::Raw{R"({"exitCode":0})"};
  transcript.add(std::move(completed));
  transcript.add(ToolCall{.tool_call_id = "job",
                          .title = "cmake --build a-very-long-build-directory",
                          .status = "exited (2)",
                          .source = acp_v1::ActivityKind::Terminal});
  transcript.add(acp_v1::Compaction{"context", "failed", {}, "Could not compact the session"});
  const auto output = draw(transcript, 42);
  EXPECT_NE(output.find("▸ Run ctest --output-on-failure  ✓ exit 0"), std::string::npos);
  EXPECT_NE(output.find("▸ Run cmake --build a-very-long…  ✗ exit 2"), std::string::npos);
  EXPECT_NE(output.find("▸ Context compaction  ✗ failed"), std::string::npos);
  EXPECT_EQ(output.find("Could not compact"), std::string::npos);
  ASSERT_TRUE(transcript.toggle_details_at(0, 4));
  EXPECT_NE(draw(transcript, 42).find("    Could not compact the session"), std::string::npos);
}

TEST(Transcript, LabelsFileReadsAndBothRowsOfPairedCommands) {
  for (const bool terminal_first : {true, false}) {
    SCOPED_TRACE(terminal_first);
    Transcript transcript;
    transcript.add(ToolCall{.tool_call_id = "read",
                            .title = "Read file '/tmp/README.md'",
                            .kind = "read",
                            .status = "completed"});
    const auto terminal = ToolCall{.tool_call_id = "paired",
                                   .title = "printf hello",
                                   .status = "exited (0)",
                                   .source = acp_v1::ActivityKind::Terminal};
    const auto call = ToolCall{.tool_call_id = "paired",
                               .title = "printf hello",
                               .kind = "execute",
                               .status = "completed"};
    transcript.add(terminal_first ? terminal : call);
    EXPECT_NE(draw(transcript, 65).find("▸ Run printf hello"), std::string::npos);
    transcript.add(terminal_first ? call : terminal);
    transcript.add(ToolCall{.tool_call_id = "standalone",
                            .title = "Run sh /tmp/script && rm /tmp/script",
                            .kind = "execute",
                            .status = "completed"});

    const auto output = draw(transcript, 65);
    EXPECT_NE(output.find("▸ Read '/tmp/README.md'  ✓ completed"), std::string::npos);
    EXPECT_NE(output.find("▸ Call printf hello  ✓ exit 0"), std::string::npos);
    EXPECT_NE(output.find("▸ Call printf hello  ✓ completed"), std::string::npos);
    EXPECT_NE(output.find("▸ Run sh /tmp/script && rm /tmp/script  ✓ completed"), std::string::npos);
    EXPECT_EQ(output.find("▸ Run printf hello"), std::string::npos);
    EXPECT_NE(draw(transcript, 10).find("▸ Read  ✓…"), std::string::npos);
  }
}

TEST(Transcript, StylesTheToolVerbAndResultSeparately) {
  using namespace ftxui;
  Transcript transcript;
  transcript.add(ToolCall{.tool_call_id = "write", .title = "Write '/tmp/test'", .kind = "write", .status = "completed"});
  const auto previous_palette = Terminal::ColorSupport();
  Terminal::SetColorSupport(Terminal::Palette16);
  const Color white = Color::White;
  const Color green = Color::GreenLight;
  const auto plain = screen_for(transcript, 45, 1);
  EXPECT_TRUE(transcript.select_details());
  const auto selected = screen_for(transcript, 45, 1);
  Terminal::SetColorSupport(previous_palette);

  EXPECT_NE(screen_text(plain).find("▸ Write '/tmp/test'  ✓ completed"), std::string::npos);
  for (const auto* screen : {&plain, &selected}) {
    for (int x = 0; x <= 31; ++x) {
      const auto& cell = screen->CellAt(x, 0);
      const bool verb = x >= 2 && x < 7;
      const bool result = x >= 21;
      EXPECT_EQ(cell.foreground_color, verb ? white : result ? ACCENT : green);
      EXPECT_EQ(cell.background_color, Color::Default);
      EXPECT_EQ(cell.bold, verb);
      EXPECT_EQ(cell.inverted, screen == &selected && !verb);
    }
  }
}

TEST(Transcript, ColorsTerminalCommandsByStateAndKeepsStatusCyanAtNarrowWidths) {
  using namespace ftxui;
  const auto previous_palette = Terminal::ColorSupport();
  Terminal::SetColorSupport(Terminal::Palette16);
  const struct {
    std::string_view status;
    std::string_view result;
    Color color;
  } cases[] = {
      {"exited (0)", "✓ exit 0", Color::GreenLight},
      {"exited (2)", "✗ exit 2", Color::RedLight},
      {"running", "… running", ATTENTION},
      {"cancelled", "× cancelled", MUTED},
  };
  for (const auto& [status, result, foreground] : cases) {
    SCOPED_TRACE(status);
    Transcript transcript;
    transcript.add(ToolCall{.tool_call_id = "job",
                            .title = "build",
                            .status = std::string(status),
                            .source = acp_v1::ActivityKind::Terminal});
    const auto wide = screen_for(transcript, 30, 1);
    EXPECT_NE(screen_text(wide).find(std::string("▸ Run build  ") + std::string(result)), std::string::npos);
    EXPECT_EQ(wide.CellAt(0, 0).foreground_color, foreground);
    EXPECT_EQ(wide.CellAt(6, 0).foreground_color, foreground);
    EXPECT_EQ(wide.CellAt(12, 0).foreground_color, foreground);
    EXPECT_EQ(wide.CellAt(13, 0).foreground_color, ACCENT);

    const auto narrow = screen_for(transcript, 7, 1);
    EXPECT_EQ(narrow.CellAt(0, 0).foreground_color, foreground);
    EXPECT_EQ(narrow.CellAt(2, 0).foreground_color, ACCENT);
  }
  Terminal::SetColorSupport(previous_palette);
}

TEST(Transcript, PreservesExpansionWhileAnActivityStreamsAndLimitsItsInlineOutput) {
  Transcript transcript;
  auto terminal = ToolCall{.tool_call_id = "job", .title = "build", .source = acp_v1::ActivityKind::Terminal};
  transcript.add(terminal);
  draw(transcript, 55);
  ASSERT_TRUE(transcript.toggle_details_at(0, 0));
  EXPECT_NE(draw(transcript, 55).find("▾ Run build  … running"), std::string::npos);
  for (int line = 1; line < 20; ++line) {
    transcript.add(acp_v1::TerminalOutputChunk{"job", "output " + std::to_string(line) + "\n"});
  }
  terminal.status = "exited (0)";
  transcript.add(terminal);
  const auto streamed = draw(transcript, 55);
  EXPECT_NE(streamed.find("▾ Run build  ✓ exit 0"), std::string::npos);
  EXPECT_NE(streamed.find("    … 9 earlier lines · M-x tools"), std::string::npos);
  EXPECT_EQ(streamed.find("    output 1 "), std::string::npos);
  EXPECT_NE(streamed.find("    output 19"), std::string::npos);
  std::vector<Row> details;
  describe_tool(details, *transcript.tool(terminal.activity_id()), 55);
  ASSERT_EQ(details.size(), 20);
  EXPECT_EQ(details.front().text, "output 1");
  EXPECT_EQ(details[18].text, "output 19");
}

TEST(Transcript, SelectsAndHighlightsHeadingsBeyondTheViewport) {
  Transcript transcript;
  transcript.add(Message{.role = Role::Thought, .text = "First thought"});
  transcript.add(ToolCall{.tool_call_id = "tool", .title = "Second heading", .raw_output = rpc::Raw{R"("details")"}});
  transcript.add(reply("reply", "one\ntwo\nthree\nfour\nfive\nsix\nseven"));
  EXPECT_EQ(draw(transcript, 45, 5).find("Second heading"), std::string::npos);
  ASSERT_TRUE(transcript.select_details());
  const auto latest = screen_for(transcript, 45, 5);
  EXPECT_NE(screen_text(latest).find("▸ Call Second heading"), std::string::npos);
  EXPECT_TRUE(latest.CellAt(0, 0).inverted);

  transcript.move_details(-1);
  const auto previous = screen_for(transcript, 45, 5);
  EXPECT_NE(previous.ToString().find("▸ Thinking(1)"), std::string::npos);
  EXPECT_TRUE(previous.CellAt(0, 0).inverted);
  EXPECT_FALSE(previous.CellAt(0, 2).inverted);
  transcript.toggle_selected_details();
  const auto expanded = draw(transcript, 45, 5);
  EXPECT_NE(expanded.find("▾ Thinking(1)"), std::string::npos);
  EXPECT_NE(expanded.find("▸ Call Second heading"), std::string::npos);

  transcript.leave_details();
  EXPECT_FALSE(screen_for(transcript, 45, 5).CellAt(0, 0).inverted);
  transcript.follow();
  EXPECT_NE(draw(transcript, 45, 5).find("seven"), std::string::npos);
}

TEST(Transcript, KeepsAClickedHeadingInPlaceWhileCollapsingAndStreamingAboveIt) {
  Transcript transcript;
  transcript.add(reply("reply", "one\ntwo\nthree\nfour\nfive\nsix"));
  transcript.add(ToolCall{.tool_call_id = "tool", .title = "Build", .raw_output = rpc::Raw{R"("one\ntwo\nthree")"}});
  draw(transcript, 42, 5);
  EXPECT_FALSE(transcript.toggle_details_at(40, 4));
  ASSERT_TRUE(transcript.toggle_details_at(1, 4));
  EXPECT_EQ(screen_for(transcript, 42, 5).CellAt(0, 3).character, "▾");
  transcript.add(reply("reply", "\nseven\neight", true));
  EXPECT_EQ(screen_for(transcript, 42, 5).CellAt(0, 3).character, "▾");
  ASSERT_TRUE(transcript.toggle_details_at(1, 3));
  EXPECT_EQ(screen_for(transcript, 42, 5).CellAt(0, 3).character, "▸");

  transcript.follow();
  EXPECT_EQ(screen_for(transcript, 42, 5).CellAt(0, 4).character, "▸");
}

TEST(Transcript, ShadesOnlyUserMessagesAndTheirSharedSeparatorsAcrossTheFullWidth) {
  using namespace ftxui;
  const auto previous_palette = Terminal::ColorSupport();
  Terminal::SetColorSupport(Terminal::Palette256);
  const Color gray = Color::Grey15;
  const Color white = Color::White;
  Transcript transcript;
  transcript.add(reply("before", "Before"));
  transcript.add(Message{.role = Role::User, .text = "1234567\nother"});
  screen_for(transcript, 8, 12);
  transcript.add(Message{.role = Role::User, .text = "Follow"});
  transcript.add(reply("after", "After"));
  transcript.add(reply("next", "Next"));
  const auto screen = screen_for(transcript, 8, 12);
  Terminal::SetColorSupport(previous_palette);

  EXPECT_EQ(screen_text(screen),
            "* Before\n        \n> 123456\n  7     \n  other \n        \n> Follow\n        \n* After \n        \n"
            "* Next  \n        \n");
  for (int y = 0; y < screen.dimy(); ++y) {
    for (int x = 0; x < screen.dimx(); ++x) {
      EXPECT_EQ(screen.CellAt(x, y).background_color, y >= 1 && y <= 7 ? gray : Color::Default);
    }
  }
  EXPECT_EQ(screen.CellAt(0, 2).foreground_color, white);
  EXPECT_EQ(screen.CellAt(2, 3).foreground_color, white);
}

TEST(Transcript, ShadesTheEdgesOfASingleUserMessageAndKeepsItVisibleInOneRow) {
  using namespace ftxui;
  const auto previous_palette = Terminal::ColorSupport();
  Terminal::SetColorSupport(Terminal::Palette16);
  const Color gray = Color::GrayDark;
  Transcript transcript;
  transcript.add(Message{.role = Role::User, .text = "First prompt"});
  const auto padded = screen_for(transcript, 20, 4);
  const auto compact = screen_for(transcript, 20, 1);
  transcript.add(reply("reply", "Answer"));
  const auto with_reply = screen_for(transcript, 20, 4);
  Terminal::SetColorSupport(previous_palette);

  for (int y = 0; y < 3; ++y) {
    EXPECT_EQ(padded.CellAt(19, y).background_color, gray);
    EXPECT_EQ(with_reply.CellAt(19, y).background_color, gray);
  }
  EXPECT_EQ(with_reply.CellAt(19, 3).background_color, Color::Default);
  EXPECT_EQ(padded.CellAt(0, 1).character, ">");
  EXPECT_EQ(compact.CellAt(0, 0).character, ">");
  EXPECT_EQ(with_reply.CellAt(0, 3).character, "*");
}

TEST(Transcript, PinsAtMostTwoPromptLinesWhileWorkingAndOnlyAfterThePromptScrollsOut) {
  const auto previous_palette = ftxui::Terminal::ColorSupport();
  ftxui::Terminal::SetColorSupport(ftxui::Terminal::Palette256);
  const ftxui::Color gray = ftxui::Color::Grey15;
  Transcript transcript;
  transcript.add(Message{.role = Role::User, .text = "Check cache\nRun tests\nDo not install"});
  transcript.add(reply("reply", "one\ntwo\nthree\nfour"));
  const auto partially_visible = screen_for(transcript, 24, 6, true);
  EXPECT_EQ(transcript.viewport_height(), 6);
  EXPECT_EQ(partially_visible.CellAt(2, 0).character, "D");

  const auto pinned_screen = screen_for(transcript, 24, 5, true);
  ftxui::Terminal::SetColorSupport(previous_palette);
  const auto pinned = pinned_screen.ToString();
  EXPECT_EQ(transcript.viewport_height(), 3);
  EXPECT_EQ(pinned_screen.CellAt(0, 0).character, ">");
  EXPECT_EQ(pinned_screen.CellAt(23, 0).background_color, gray);
  EXPECT_EQ(pinned_screen.CellAt(23, 1).background_color, gray);
  EXPECT_EQ(pinned_screen.CellAt(23, 2).background_color, ftxui::Color::Default);
  EXPECT_NE(pinned.find("> Check cache"), std::string::npos);
  EXPECT_NE(pinned.find("  Run tests…"), std::string::npos);
  EXPECT_EQ(pinned.find("Do not install"), std::string::npos);
  EXPECT_NE(pinned.find("four"), std::string::npos);

  transcript.scroll(-3);
  EXPECT_EQ(screen_for(transcript, 24, 5, true).CellAt(2, 0).character, "D");
  EXPECT_EQ(transcript.viewport_height(), 5);
  transcript.follow();
  EXPECT_NE(screen_for(transcript, 24, 2, true).ToString().find("> Check cache…"), std::string::npos);
  EXPECT_EQ(transcript.viewport_height(), 1);
  EXPECT_EQ(screen_for(transcript, 24, 1, true).ToString().find("Check cache"), std::string::npos);

  EXPECT_EQ(draw(transcript, 24, 5).find("Check cache"), std::string::npos);
  EXPECT_EQ(transcript.viewport_height(), 5);
}

TEST(Transcript, WaitsForANewPromptAndPinsTheLatestInsertedMessage) {
  Transcript transcript;
  const Message old{.role = Role::User, .text = "Previous prompt", .id = "old", .upsert = true};
  transcript.add(old);
  transcript.add(reply("a", "one\ntwo\nthree\nfour"));
  EXPECT_NE(screen_for(transcript, 24, 4, true).ToString().find("Previous prompt"), std::string::npos);

  transcript.await_prompt();
  transcript.add(old);
  EXPECT_EQ(screen_for(transcript, 24, 4, true).ToString().find("Previous prompt"), std::string::npos);

  const Message newer{.role = Role::User, .text = "New prompt", .id = "new", .upsert = true};
  transcript.add(newer);
  transcript.add(reply("b", "next\nnext\nnext\nnext"));
  transcript.add(old);
  const auto pinned = screen_for(transcript, 24, 4, true).ToString();
  EXPECT_NE(pinned.find("> New prompt"), std::string::npos);
  EXPECT_EQ(pinned.find("Previous prompt"), std::string::npos);
}

TEST(Transcript, UsesScreenCoordinatesForFoldedHeadingsBelowThePinnedPrompt) {
  Transcript transcript;
  transcript.add(Message{.role = Role::User, .text = "Run checks\nReview output"});
  transcript.add(reply("a", "one\ntwo\nthree\nfour"));
  transcript.add(ToolCall{.tool_call_id = "job", .title = "Verify", .raw_output = rpc::Raw{R"("Passed")"}});
  EXPECT_EQ(screen_for(transcript, 38, 7, true).CellAt(0, 6).character, "▸");
  EXPECT_FALSE(transcript.toggle_details_at(0, 0));
  ASSERT_TRUE(transcript.toggle_details_at(0, 6));
  EXPECT_EQ(screen_for(transcript, 38, 7, true).CellAt(0, 5).character, "▾");
  EXPECT_EQ(screen_for(transcript, 38, 7).CellAt(0, 5).character, "▾");
}

}  // namespace
}  // namespace mitten::tui
