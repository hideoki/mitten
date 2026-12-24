#include "tui_transcript.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <ranges>
#include <ftxui/screen/cell.hpp>
#include <ftxui/screen/string.hpp>
#include <ftxui/screen/terminal.hpp>

#include "tui_tool_details.hpp"

namespace mitten::tui {
namespace {

using acp::Message;
using acp::ToolCall;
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

TEST(TuiRows, ClipsWideTextUsingTerminalColumns) {
  EXPECT_EQ(fit_head("猫犬鳥", 4), "猫…");
  EXPECT_EQ(fit_tail("猫犬鳥", 4), "…鳥");
  EXPECT_EQ(fit_head("猫犬鳥", 5), "猫犬…");
  EXPECT_EQ(fit_tail("猫犬鳥", 5), "…犬鳥");
}

TEST(TuiRows, AlignsContinuationAndTracksPrefixBytesSeparately) {
  std::vector<Row> rows;
  wrap(rows, "猫犬", 5, StyleRole::Plain, "界 ");
  ASSERT_EQ(rows.size(), 2);
  EXPECT_EQ(rows[0].text, "界 猫");
  EXPECT_EQ(rows[0].copy_prefix, std::string_view("界 ").size());
  EXPECT_EQ(rows[1].text, "   犬");
  EXPECT_EQ(rows[1].copy_prefix, 3);
}

TEST(Transcript, SummarizesPartialDiffsAndAlignsWrappedChanges) {
  ToolCall tool{.tool_call_id = "edit", .content = {{acp::ToolContent{
      .type = "diff", .path = "a.cc", .old_text = "context\n    old\n",
      .new_text = "context\n    界界界界\n    next\n"}}}};
  std::vector<Row> rows;
  describe_tool(rows, tool, 12);
  const auto text = std::views::transform(rows, &Row::text);
  EXPECT_TRUE(std::ranges::contains(text, "a.cc  +2 -1"));
  EXPECT_TRUE(std::ranges::contains(text, "-     old"));
  EXPECT_TRUE(std::ranges::contains(text, "+     界界界"));
  EXPECT_TRUE(std::ranges::contains(text, "  界"));
  EXPECT_TRUE(std::ranges::contains(text, "+     next"));
  EXPECT_FALSE(std::ranges::any_of(text, [](const auto& row) { return row.starts_with('1'); }));
  EXPECT_TRUE(std::ranges::any_of(
      rows, [](const Row& row) { return row.text == "-     old" && row.role == StyleRole::DiffRemoved; }));
  EXPECT_TRUE(std::ranges::any_of(
      rows, [](const Row& row) { return row.text == "+     next" && row.role == StyleRole::DiffAdded; }));
}

TEST(Transcript, NumbersGitPatchLinesFromExplicitHunkRanges) {
  ToolCall tool{.tool_call_id = "edit", .content = {{acp::ToolContent{
      .type = "diff", .changes = {{acp::FileChange{.operation = "modify", .path = "a.cc"}}},
      .patch = acp::ToolPatch{"git_patch", "@@ -40,2 +70,3 @@\n same\n-old\n+new\n+more\n"}}}}};
  std::vector<Row> rows;
  describe_tool(rows, tool, 80);
  const auto text = std::views::transform(rows, &Row::text);
  EXPECT_TRUE(std::ranges::contains(text, "modify  a.cc"));
  EXPECT_TRUE(std::ranges::contains(text, "Patch  +2 -1"));
  EXPECT_TRUE(std::ranges::contains(text, "40 70   same"));
  EXPECT_TRUE(std::ranges::contains(text, "41    - old"));
  EXPECT_TRUE(std::ranges::contains(text, "   72 + more"));
}

TEST(PermissionToolDetails, EscapesControlsAndKeepsLiteralEscapeSequencesDistinct) {
  EXPECT_EQ(permission_value("a\tb\rc\x1b[31m d\nnext\\t雪\u202e\u200b\u0085"),
            R"("a\tb\rc\u{1b}[31m d\nnext\\t雪\u{202e}\u{200b}\u{85}")");
  EXPECT_EQ(permission_value("a    b"), R"("a    b")");
  EXPECT_EQ(permission_value("a\\tb"), R"("a\\tb")");
  EXPECT_EQ(permission_value(std::string_view{"\0\xff", 2}), R"("\u{0}\x{ff}")");

  std::vector<Row> rows;
  describe_permission(rows, {.subject = acp::PermissionCommand{"long\tcmd\nnext", "/tmp", {}, {}}}, 12);
  ASSERT_GE(rows.size(), 3u);
  EXPECT_EQ(rows[0].text, R"(Command  "lo)");
  EXPECT_EQ(rows[1].text, R"(ng\tcmd\n)");
  EXPECT_EQ(rows[2].text, R"(next")");
}

TEST(PermissionToolDetails, EscapesToolCommandsAndStructuredPathsOnlyForApproval) {
  const ToolCall tool{
      .tool_call_id = "approval",
      .kind = "execute",
      .locations = {{acp::Location{.path = "/dir/location\tname", .line = 5}}},
      .content = {{acp::ToolContent{.type = "content", .path = "/dir/entry\\tname"},
                   acp::ToolContent{.type = "diff", .path = "/dir/diff\rname", .new_text = "added\t\\t\n"},
                   acp::ToolContent{
                       .type = "diff",
                       .changes = {{acp::FileChange{
                           .operation = "move", .path = "/dir/new\nname", .old_path = "/dir/old\x1b[31mname"}}}}}},
      .raw_input = rpc::Raw{R"({"cmd":"printf\tvalue\r\u001b[31m\nnext\\t","unrecognized":true})"},
  };

  std::vector<Row> rows;
  describe_permission(rows, {.title = "Review", .subject = tool}, 80);
  EXPECT_TRUE(std::ranges::contains(rows, R"(Path  "/dir/location\tname":5)", &Row::text));
  EXPECT_TRUE(std::ranges::contains(rows, R"(Command  "printf\tvalue\r\u{1b}[31m\n)", &Row::text));
  EXPECT_TRUE(std::ranges::contains(rows, R"(next\\t")", &Row::text));
  EXPECT_TRUE(std::ranges::contains(rows, R"("/dir/entry\\tname")", &Row::text));
  EXPECT_TRUE(std::ranges::contains(rows, R"("/dir/diff\rname"  +1 -0)", &Row::text));
  EXPECT_TRUE(std::ranges::contains(rows, R"(+ added\t\\t)", &Row::text));
  EXPECT_TRUE(std::ranges::contains(rows, R"(move  "/dir/old\u{1b}[31mname" →  "/dir/new\nname")", &Row::text));
  EXPECT_TRUE(std::ranges::contains(rows, R"("unrecognized"  true)", &Row::text));
  EXPECT_FALSE(std::ranges::contains(rows, "Raw input", &Row::text));

  rows.clear();
  describe_permission(rows, {.title = "Review", .subject = tool}, 80, true);
  EXPECT_TRUE(std::ranges::contains(rows, "Raw input", &Row::text));

  rows.clear();
  describe_tool(rows, tool, 80);
  EXPECT_TRUE(std::ranges::contains(rows, "/dir/location    name:5", &Row::text));
  EXPECT_TRUE(std::ranges::contains(rows, "/dir/diffname  +1 -0", &Row::text));
  EXPECT_FALSE(std::ranges::any_of(rows, [](const auto& row) { return row.text.starts_with("Command  "); }));
}

TEST(Transcript, ResolvesInteractionsInPlaceAcrossDetailLevels) {
  using namespace acp;
  const InteractionId id{InteractionId::Kind::Permission, 1};
  const InteractionStarted request{id, PermissionRequest{.title = "Review example"}};
  Transcript transcript(TranscriptDetailLevel::Compact);
  transcript.add(Message{Role::Agent, "Before request"});
  transcript.add(request);
  transcript.add(Message{Role::Agent, "After request"});
  transcript.add(request);
  ASSERT_EQ(transcript.content().entries().size(), 3);
  EXPECT_TRUE(draw(transcript, 70).contains("Permission request · Pending"));
  transcript.add(InteractionResolved{id, InteractionResolved::Outcome::Selected,
                                     PermissionOption{"allow-id", "Allow for this project", "allow_always"}});
  const auto collapsed = draw(transcript, 70);
  const auto heading = collapsed.find("Permission request · Allow always");
  ASSERT_NE(heading, std::string::npos);
  EXPECT_LT(collapsed.find("Before request"), heading);
  EXPECT_LT(heading, collapsed.find("After request"));
  EXPECT_FALSE(collapsed.contains("Review example"));
  ASSERT_TRUE(transcript.select_details());
  transcript.toggle_selected_details();
  const auto expanded = draw(transcript, 70);
  EXPECT_TRUE(expanded.contains("Review example"));
  EXPECT_TRUE(expanded.contains(R"(Choice  "Allow for this project" [allow_always])"));
  transcript.add(InteractionResolved{{InteractionId::Kind::Permission, 3}, InteractionResolved::Outcome::Withdrawn});
  EXPECT_EQ(transcript.content().entries().size(), 3);
}

TEST(Transcript, ShowsColoredLineCountsWhenAnEditCompletes) {
  using namespace ftxui;
  Transcript transcript;
  ToolCall edit{
      .tool_call_id = "edit",
      .title = "Edited",
      .kind = "edit",
      .status = "in_progress",
      .content = {{acp::ToolContent{.type = "diff", .old_text = "old\n", .new_text = "new\n"},
                   acp::ToolContent{.type = "diff",
                                       .changes = {{acp::FileChange{.operation = "modify", .path = "b.cc"}}},
                                       .patch = acp::ToolPatch{"git_patch",
                                                                  "--- a/b.cc\n+++ b/b.cc\n"
                                                                  "@@ -1,2 +1,3 @@\n"
                                                                  "-a\n-b\n+c\n+d\n+e\n"}}}}};
  transcript.add(edit);
  EXPECT_EQ(draw(transcript, 36, 1).find("(+"), std::string::npos);

  edit.status = "completed";
  transcript.add(std::move(edit));
  const auto previous_palette = Terminal::ColorSupport();
  Terminal::SetColorSupport(Terminal::Palette16);
  const auto screen = screen_for(transcript, 36, 1);
  const auto heading = screen_text(screen);
  EXPECT_TRUE(heading.starts_with("+ Edit Edited(+4 -3) ✓ completed")) << heading;
  EXPECT_EQ(screen.CellAt(14, 0).foreground_color, Color(Color::GreenLight));
  EXPECT_EQ(screen.CellAt(17, 0).foreground_color, Color(Color::RedLight));
  Terminal::SetColorSupport(previous_palette);
  EXPECT_EQ(draw(transcript, 15, 1).find("(+"), std::string::npos);
}

TEST(Transcript, OmitsLineCountsForIncompletePatches) {
  Transcript transcript;
  transcript.add(ToolCall{
      .tool_call_id = "edit",
      .title = "Edited",
      .kind = "edit",
      .status = "completed",
      .content = {{acp::ToolContent{.type = "diff",
                                       .changes = {{acp::FileChange{.path = "a.cc"}}},
                                       .patch = acp::ToolPatch{"git_patch", "@@ -1,2 +1,3 @@\n-old\n+new\n"}}}}});
  EXPECT_TRUE(draw(transcript, 50, 1).starts_with("+ Edit Edited  ✓ completed"));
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
  EXPECT_EQ(std::get<MarkdownFileTarget>(links.entries[links.reply_start + links.selected].target).path, "two.cpp");
}

std::string underlined_text(const ftxui::Screen& screen) {
  std::string result;
  for (int y = 0; y < screen.dimy(); ++y) {
    for (int x = 0; x < screen.dimx(); ++x) {
      const auto& cell = screen.CellAt(x, y);
      if (cell.underlined && !cell.character.empty()) result += cell.character;
    }
  }
  return result;
}

TEST(Transcript, UnderlinesOnlySupportedLinksIncludingWrappedAndListedOnes) {
  Transcript transcript;
  transcript.add(reply("reply", "Open [the wrapped guide](docs/guide.md) now `[code](a.md)` [bad](ftp://x.test/a)\n"
                                "- item [list](list.md)\n"
                                "```\n[fenced](b.md)\n```\n"
                                "| Name | Value |\n| --- | --- |\n| [cell](cell.md) | plain |"));
  EXPECT_EQ(underlined_text(screen_for(transcript, 80, 12)),
            "[the wrapped guide](docs/guide.md)[list](list.md)[cell](cell.md)");
  EXPECT_EQ(underlined_text(screen_for(transcript, 14, 25)),
            "[the wrapped guide](docs/guide.md)[list](list.md)[cell](cell.md)");
}

TEST(Transcript, ExposesLinksFromOlderRepliesAndPrefersThemWhenTheCurrentReplyHasNone) {
  Transcript transcript;
  transcript.add(reply("old", "See [old](old.md)"));
  transcript.add(reply("older-plain", "No links here"));
  draw(transcript, 40, 25);
  auto links = transcript.file_links();
  ASSERT_EQ(links.entries.size(), 1u);
  EXPECT_EQ(links.reply_count, 0u);
  EXPECT_TRUE(links.prefers_all);
  EXPECT_EQ(links.selected, 0);

  transcript.add(reply("new", "See [new](new.md)"));
  draw(transcript, 40, 25);
  links = transcript.file_links();
  ASSERT_EQ(links.entries.size(), 2u);
  EXPECT_FALSE(links.prefers_all);
  EXPECT_EQ(links.reply_count, 1u);
  EXPECT_EQ(links.reply_start, 1u);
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

  transcript.scroll(2);
  EXPECT_TRUE(draw(transcript, 32, 1).contains("two"));
  EXPECT_EQ(transcript.search_query(), "needle");
  transcript.repeat_search(true);
  EXPECT_NE(draw(transcript, 32, 1).find("needle last"), std::string::npos);
  transcript.repeat_search(false);
  EXPECT_NE(draw(transcript, 32, 1).find("Needle first"), std::string::npos);
  transcript.finish_search(false);
  EXPECT_NE(draw(transcript, 32, 1).find("four"), std::string::npos);
  ASSERT_TRUE(transcript.start_search(false));
  transcript.edit_search("needle");
  EXPECT_NE(draw(transcript, 32, 1).find("needle last"), std::string::npos);
  transcript.scroll(1);
  transcript.finish_search(true);
  EXPECT_TRUE(draw(transcript, 32, 1).contains("four"));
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
  const acp::ActivityId id{acp::ActivityKind::Terminal, "terminal"};
  transcript.add(acp::ToolCall{
      .tool_call_id = id.id, .source = id.kind, .terminal_output = "a界" + filler});
  ASSERT_NE(transcript.tool(id), nullptr);
  EXPECT_EQ(transcript.tool(id)->terminal_output, "界" + filler);

  transcript.add(acp::TerminalOutputChunk{id.id, "!"});
  EXPECT_EQ(transcript.tool(id)->terminal_output, filler + "!");
}

TEST(Transcript, GroupsConsecutiveThoughtsAndPreviewsOnlyTheLatestThought) {
  Transcript transcript;
  transcript.add(Message{.role = Role::Thought, .text = "First", .append = true, .id = "a"});
  transcript.add(Message{.role = Role::Thought, .text = " thought", .append = true, .id = "a"});
  ASSERT_NE(draw(transcript, 80).find("+ Thinking(1)  First thought"), std::string::npos);

  transcript.add(Message{.role = Role::Thought, .text = "Second thought", .id = "b", .upsert = true});
  transcript.add(Message{.role = Role::Thought, .text = "Third thought", .id = "c", .upsert = true});
  transcript.add(reply("reply", "A reply"));
  transcript.add(Message{.role = Role::Thought, .text = "Separate thought"});
  const auto folded = draw(transcript, 80);
  EXPECT_NE(folded.find("+ Thinking(3)  Third thought"), std::string::npos);
  EXPECT_NE(folded.find("+ Thinking(1)  Separate thought"), std::string::npos);
  EXPECT_EQ(folded.find("First thought"), std::string::npos);
  EXPECT_EQ(folded.find("Second thought"), std::string::npos);

  ASSERT_TRUE(transcript.toggle_details_at(0, 0));
  transcript.add(Message{.role = Role::Thought, .text = "Updated second thought", .id = "b", .upsert = true});
  const auto expanded = draw(transcript, 80);
  const auto first = expanded.find("    • First thought");
  const auto second = expanded.find("    • Updated second thought");
  const auto third = expanded.find("    • Third thought");
  EXPECT_NE(expanded.find("- Thinking(3)"), std::string::npos);
  EXPECT_LT(first, second);
  EXPECT_LT(second, third);
  EXPECT_LT(third, expanded.find("* A reply"));
  EXPECT_NE(expanded.find("+ Thinking(1)  Separate thought"), std::string::npos);
}

TEST(Transcript, CompactUsesTheCollapsedThinkingHeadingForTheTrailingThought) {
  Transcript compact(TranscriptDetailLevel::Compact);
  Transcript collapsed;
  for (auto* transcript : {&compact, &collapsed}) {
    transcript->add(Message{.role = Role::Thought, .text = "An earlier thought"});
    transcript->add(Message{.role = Role::Thought, .text = "The latest thought has a long single-line preview"});
  }
  for (const int width : {1, 25, 80}) {
    SCOPED_TRACE(width);
    EXPECT_EQ(draw(compact, width), draw(collapsed, width));
  }
  ASSERT_TRUE(compact.toggle_details_at(0, 0));
  EXPECT_TRUE(draw(compact, 80).starts_with("- Thinking(2)"));
  EXPECT_TRUE(draw(compact, 80).contains("• An earlier thought"));
  compact.add(ToolCall{.tool_call_id = "read", .kind = "read", .status = "completed"});
  EXPECT_FALSE(compact.toggle_details_at(0, 0));
  const auto output = draw(compact, 80);
  EXPECT_TRUE(output.starts_with("+ Succeeded - Read(1)"));
  EXPECT_FALSE(output.contains("Thinking"));
}

TEST(Transcript, FormatsCommandAndActivityStatusInSingleLineHeadings) {
  Transcript transcript;
  const auto execute = ToolCall{.tool_call_id = "execute",
                                .title = "Run tests",
                                .kind = "execute",
                                .status = "in_progress",
                                .raw_input = rpc::Raw{R"({"command":"ctest --output-on-failure"})"}};
  transcript.add(execute);
  EXPECT_NE(draw(transcript, 48).find("+ Run ctest --output-on-failure  … running"), std::string::npos);

  auto completed = execute;
  completed.status = "completed";
  completed.raw_output = rpc::Raw{R"({"exitCode":0})"};
  transcript.add(std::move(completed));
  transcript.add(ToolCall{.tool_call_id = "job",
                          .title = "cmake --build a-very-long-build-directory",
                          .status = "exited (2)",
                          .source = acp::ActivityKind::Terminal});
  transcript.add(acp::Compaction{"context", "failed", {}, "Could not compact the session"});
  const auto output = draw(transcript, 42);
  EXPECT_NE(output.find("+ Run ctest --output-on-failure  ✓ exit 0"), std::string::npos);
  EXPECT_NE(output.find("+ Run cmake --build a-very-long…  ✗ exit 2"), std::string::npos);
  EXPECT_NE(output.find("+ Context compaction  ✗ failed"), std::string::npos);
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
                                   .source = acp::ActivityKind::Terminal};
    const auto call = ToolCall{.tool_call_id = "paired",
                               .title = "printf hello",
                               .kind = "execute",
                               .status = "completed"};
    transcript.add(terminal_first ? terminal : call);
    EXPECT_NE(draw(transcript, 65).find("+ Run printf hello"), std::string::npos);
    transcript.add(terminal_first ? call : terminal);
    transcript.add(ToolCall{.tool_call_id = "standalone",
                            .title = "Run sh /tmp/script && rm /tmp/script",
                            .kind = "execute",
                            .status = "completed"});

    const auto output = draw(transcript, 65);
    EXPECT_NE(output.find("+ Read '/tmp/README.md'  ✓ completed"), std::string::npos);
    EXPECT_NE(output.find("+ Call printf hello  ✓ exit 0"), std::string::npos);
    EXPECT_NE(output.find("+ Call printf hello  ✓ completed"), std::string::npos);
    EXPECT_NE(output.find("+ Run sh /tmp/script && rm /tmp/script  ✓ completed"), std::string::npos);
    EXPECT_EQ(output.find("+ Run printf hello"), std::string::npos);
    EXPECT_NE(draw(transcript, 10).find("+ Read  ✓…"), std::string::npos);
  }
}

TEST(Transcript, CompactCountsExplicitlyLinkedShellRecordsOnceInTheirOutcome) {
  using acp::ActivityKind;
  Transcript transcript(TranscriptDetailLevel::Compact);
  auto terminal = ToolCall{.tool_call_id = "display-terminal",
                           .title = "printf hello",
                           .status = "exited (0)",
                           .source = ActivityKind::Terminal};
  transcript.add(terminal);
  transcript.add(reply("separator", "An intervening reply"));
  EXPECT_TRUE(draw(transcript, 90).contains("Succeeded - Run(1)"));

  auto execute = ToolCall{
      .tool_call_id = "shell-call", .title = "/bin/zsh -lc 'printf hello'", .kind = "execute", .status = "completed"};
  const acp::ToolContent link{.type = "terminal", .terminal_id = terminal.tool_call_id};
  transcript.add(execute);
  transcript.add(acp::ToolContentChunk{execute.tool_call_id, link});
  execute.content = std::vector{link};
  transcript.add(execute);
  transcript.add(acp::TerminalOutputChunk{terminal.tool_call_id, "original terminal output"});
  auto independent = execute;
  independent.tool_call_id = "repeat";
  independent.content.reset();
  transcript.add(independent);
  auto same_id = independent;
  same_id.tool_call_id = terminal.tool_call_id;
  transcript.add(same_id);

  auto output = draw(transcript, 90);
  ASSERT_TRUE(output.contains("Succeeded - Run(3)")) << output;
  EXPECT_FALSE(output.contains("Succeeded - Run(1)")) << output;
  EXPECT_FALSE(output.contains("printf hello"));

  terminal.status = "exited (2)";
  transcript.add(terminal);
  output = draw(transcript, 90);
  EXPECT_TRUE(output.contains("Succeeded - Run(2)")) << output;
  EXPECT_TRUE(output.contains("Failed - Run(1)")) << output;
  execute.status = "failed";
  transcript.add(execute);
  EXPECT_EQ(draw(transcript, 90), output);
  EXPECT_FALSE(output.contains("✗ exit 2"));
  EXPECT_FALSE(output.contains("✗ failed"));
  EXPECT_FALSE(output.contains("printf hello"));
  ASSERT_EQ(transcript.tools().size(), 4);
  EXPECT_EQ(transcript.tool(terminal.activity_id())->terminal_output, "original terminal output");

  execute.content.reset();
  transcript.add(execute);
  output = draw(transcript, 90);
  const auto first_failure = output.find("Failed - Run(1)");
  const auto intervening_reply = output.find("An intervening reply");
  ASSERT_NE(first_failure, std::string::npos);
  ASSERT_NE(intervening_reply, std::string::npos);
  EXPECT_LT(first_failure, intervening_reply);
  EXPECT_NE(output.find("Failed - Run(1)", intervening_reply), std::string::npos);
  transcript.set_detail_level(TranscriptDetailLevel::Expanded);
  output = draw(transcript, 90);
  EXPECT_TRUE(output.contains("original terminal output"));
  EXPECT_TRUE(output.contains("/bin/zsh -lc 'printf hello'"));
}

TEST(Transcript, CompactUsesLateTerminalFailureForTheFirstReferencingTool) {
  using acp::ActivityKind;
  Transcript transcript(TranscriptDetailLevel::Compact);
  const std::vector content{acp::ToolContent{.type = "terminal", .terminal_id = "display"}};
  auto command = ToolCall{.tool_call_id = "command", .kind = "execute", .status = "completed", .content = content};
  transcript.add(command);
  transcript.add(reply("boundary", "An intervening reply"));
  transcript.add(ToolCall{.tool_call_id = "inspect", .status = "completed", .content = content});
  auto terminal = ToolCall{.tool_call_id = "display", .title = "Background command", .source = ActivityKind::Terminal};
  transcript.add(terminal);
  EXPECT_TRUE(draw(transcript, 90).contains("Background command  … running"));

  terminal.status = "exited (0) SIGTERM";
  transcript.add(terminal);
  auto output = draw(transcript, 90);
  EXPECT_TRUE(output.starts_with("+ Failed - Run(1)")) << output;
  EXPECT_TRUE(output.contains("Succeeded - Call(1)")) << output;
  EXPECT_FALSE(output.contains("Background command"));
  EXPECT_FALSE(output.contains("Succeeded - Run(1)"));

  command.content.reset();
  transcript.add(command);
  output = draw(transcript, 90);
  EXPECT_TRUE(output.contains("Succeeded - Run(1)")) << output;
  EXPECT_TRUE(output.contains("Failed - Call(1)")) << output;
  EXPECT_FALSE(output.contains("Failed - Run(1)"));
}

TEST(Transcript, CompactSummarizesExitFailuresCancellationsAndUnspecifiedOutcomes) {
  Transcript transcript(TranscriptDetailLevel::Compact);
  transcript.add(ToolCall{.tool_call_id = "ok", .kind = "read", .status = "completed"});
  transcript.add(ToolCall{.tool_call_id = "test",
                          .title = "Expect nonzero",
                          .kind = "execute",
                          .status = "completed",
                          .raw_output = rpc::Raw{R"({"exitCode":1})"}});
  transcript.add(ToolCall{.tool_call_id = "edit", .kind = "edit", .status = "failed"});
  transcript.add(ToolCall{.tool_call_id = "cancelled", .kind = "write", .status = "cancelled"});
  transcript.add(ToolCall{.tool_call_id = "terminal", .status = "exited", .source = acp::ActivityKind::Terminal});
  const auto previous_palette = ftxui::Terminal::ColorSupport();
  ftxui::Terminal::SetColorSupport(ftxui::Terminal::Palette16);
  const ftxui::Color success = ftxui::Color::GreenLight;
  const ftxui::Color failure = ftxui::Color::RedLight;
  const auto screen = screen_for(transcript, 90, 25);
  const bool selected = transcript.select_details();
  const auto selected_screen = screen_for(transcript, 90, 25);
  ftxui::Terminal::SetColorSupport(previous_palette);
  const auto output = screen_text(screen);
  EXPECT_TRUE(output.starts_with("+ Succeeded - Read(1)")) << output;
  EXPECT_TRUE(output.contains("\n  Failed - Run(1) Edit(1)")) << output;
  EXPECT_EQ(screen.CellAt(2, 0).foreground_color, ftxui::Color::Default);
  EXPECT_TRUE(screen.CellAt(2, 0).bold);
  EXPECT_EQ(screen.CellAt(2, 1).foreground_color, ftxui::Color::Default);
  EXPECT_TRUE(screen.CellAt(2, 1).bold);
  constexpr int success_count_column = std::string_view("  Succeeded - ").size();
  constexpr int failure_count_column = std::string_view("  Failed - ").size();
  EXPECT_EQ(screen.CellAt(success_count_column, 0).foreground_color, success);
  EXPECT_EQ(screen.CellAt(failure_count_column, 1).foreground_color, failure);
  EXPECT_TRUE(selected);
  EXPECT_TRUE(selected_screen.CellAt(2, 0).inverted);
  EXPECT_TRUE(selected_screen.CellAt(success_count_column, 0).inverted);
  EXPECT_TRUE(output.contains("\n  Cancelled - Write(1)")) << output;
  EXPECT_TRUE(output.contains("\n  Finished - Run(1)")) << output;
  EXPECT_FALSE(output.contains("Expect nonzero"));
  const auto narrow = draw(transcript, 14);
  EXPECT_TRUE(narrow.starts_with("+ Succeeded -")) << narrow;
  EXPECT_TRUE(narrow.contains("\n  Read(1)")) << narrow;
}

TEST(Transcript, CompactKeepsConcurrentWorkLatestThoughtAndConversation) {
  Transcript transcript(TranscriptDetailLevel::Compact);
  transcript.add(Message{.role = Role::User, .text = "First question"});
  transcript.add(Message{.role = Role::Thought, .text = "Historical reasoning"});
  auto read = ToolCall{.tool_call_id = "read", .title = "Read first file", .kind = "read", .status = "in_progress"};
  auto write = ToolCall{.tool_call_id = "write", .title = "Write second file", .kind = "write", .status = "pending"};
  transcript.add(read);
  transcript.add(write);
  transcript.add(Message{.role = Role::Thought, .text = "Previous fragment"});
  transcript.add(Message{.role = Role::Thought, .text = "Latest reasoning"});
  auto output = draw(transcript, 85);
  EXPECT_TRUE(output.contains("> First question"));
  EXPECT_TRUE(output.contains("Read first file  … running"));
  EXPECT_TRUE(output.contains("Write second file  · pending"));
  EXPECT_TRUE(output.contains("+ Thinking(2)  Latest reasoning"));
  EXPECT_FALSE(output.contains("Historical reasoning"));
  EXPECT_FALSE(output.contains("Previous fragment"));
  ASSERT_TRUE(transcript.select_details());
  transcript.toggle_selected_details();
  output = draw(transcript, 85);
  EXPECT_TRUE(output.contains("- Thinking(2)"));
  EXPECT_TRUE(output.contains("• Previous fragment"));
  EXPECT_FALSE(output.contains("Historical reasoning"));

  read.status = "completed";
  transcript.add(read);
  output = draw(transcript, 85);
  EXPECT_TRUE(output.contains("Succeeded - Read(1)"));
  EXPECT_FALSE(output.contains("Read first file"));
  EXPECT_TRUE(output.contains("Write second file  · pending"));
  EXPECT_TRUE(output.contains("- Thinking(2)"));

  write.status = "completed";
  transcript.add(write);
  transcript.add(reply("limited", "Usage limit reached"));
  transcript.add(reply("limited", " for this turn", true));
  transcript.add(acp::Notice{"error", "Usage limit reached", "Try again later"});
  transcript.add(acp::Notice{"warning", "Work suspended", {}});
  transcript.add(ToolCall{.tool_call_id = "edit", .kind = "edit", .status = "completed"});
  output = draw(transcript, 85);
  EXPECT_TRUE(output.contains("Succeeded - Read(1) Write(1)"));
  EXPECT_TRUE(output.contains("Succeeded - Edit(1)"));
  EXPECT_TRUE(output.contains("Usage limit reached for this turn"));
  EXPECT_TRUE(output.contains("Error · Usage limit reached"));
  EXPECT_TRUE(output.contains("Try again later"));
  EXPECT_TRUE(output.contains("Warning · Work suspended"));
  EXPECT_FALSE(output.contains("Latest reasoning"));
}

TEST(Transcript, OpensCompactGroupsIndependentlyAndShowsStreamingOutput) {
  Transcript transcript(TranscriptDetailLevel::Compact);
  transcript.add(Message{.role = Role::Thought, .text = "First group thought"});
  transcript.add(ToolCall{.tool_call_id = "first",
                          .title = "Read document",
                          .kind = "read",
                          .status = "completed",
                          .raw_output = rpc::Raw{R"("First group output")"}});
  transcript.add(reply("boundary", "An intervening reply"));
  const auto terminal = ToolCall{.tool_call_id = "second",
                                 .title = "Second command",
                                 .status = "exited (0)",
                                 .source = acp::ActivityKind::Terminal,
                                 .terminal_output = "Second group output"};
  transcript.add(terminal);
  auto output = draw(transcript, 90);
  EXPECT_TRUE(output.starts_with("+ Succeeded - Read(1)")) << output;
  EXPECT_TRUE(output.contains("+ Succeeded - Run(1)")) << output;
  EXPECT_FALSE(output.contains("First group output"));

  ASSERT_TRUE(transcript.toggle_details_at(0, 0));
  output = draw(transcript, 90);
  EXPECT_TRUE(output.starts_with("- Succeeded - Read(1)")) << output;
  EXPECT_TRUE(output.contains("First group thought"));
  EXPECT_TRUE(output.contains("First group output"));
  EXPECT_FALSE(output.contains("Second group output"));

  ASSERT_TRUE(transcript.select_details());
  transcript.toggle_selected_details();
  output = draw(transcript, 90);
  EXPECT_TRUE(output.contains("- Succeeded - Run(1)")) << output;
  EXPECT_TRUE(output.contains("First group output"));
  EXPECT_TRUE(output.contains("Second group output"));
  transcript.add(acp::TerminalOutputChunk{terminal.tool_call_id, " streamed"});
  EXPECT_TRUE(draw(transcript, 90).contains("Second group output streamed"));
  auto running = terminal;
  running.status.reset();
  running.terminal_output.reset();
  transcript.add(running);
  output = draw(transcript, 90);
  EXPECT_TRUE(output.contains("- Activity")) << output;
  EXPECT_TRUE(output.contains("Second group output streamed"));
  running.status = terminal.status;
  transcript.add(running);
  draw(transcript, 90);

  transcript.move_details(-1);
  transcript.toggle_selected_details();
  output = draw(transcript, 90);
  EXPECT_TRUE(output.starts_with("+ Succeeded - Read(1)")) << output;
  EXPECT_FALSE(output.contains("First group output"));
  EXPECT_TRUE(output.contains("Second group output streamed"));

  transcript.set_detail_level(TranscriptDetailLevel::Compact);
  output = draw(transcript, 90);
  EXPECT_TRUE(output.contains("+ Succeeded - Run(1)")) << output;
  EXPECT_FALSE(output.contains("Second group output"));
}

TEST(Transcript, RevealsCompactDetailsBelowAMultilineHeadingAtTheBottomOfTheViewport) {
  Transcript transcript(TranscriptDetailLevel::Compact);
  transcript.add(reply("earlier", "Earlier\n\nMore lines\n\nFinal earlier line"));
  transcript.add(ToolCall{.tool_call_id = "ok", .title = "One command", .kind = "execute", .status = "completed"});
  transcript.add(ToolCall{.tool_call_id = "failure", .kind = "read", .status = "failed"});
  transcript.add(reply("later", "Later reply"));
  const auto history = draw(transcript, 75);
  const auto heading = history.find("+ Succeeded");
  ASSERT_NE(heading, std::string::npos);
  const auto row = std::ranges::count(std::string_view(history).substr(0, heading), '\n');
  ASSERT_GE(row, 2);
  draw(transcript, 75, 3);
  transcript.scroll(-100);
  transcript.scroll(static_cast<int>(row) - 2);
  EXPECT_TRUE(draw(transcript, 75, 3).contains("+ Succeeded - Run(1)"));
  ASSERT_TRUE(transcript.toggle_details_at(0, 2));
  const auto opened = draw(transcript, 75, 3);
  EXPECT_TRUE(opened.starts_with("- Succeeded - Run(1)")) << opened;
  EXPECT_TRUE(opened.contains("· Run One command")) << opened;
}

TEST(Transcript, GlobalLevelsResetOverridesAndApplyToNewEntries) {
  Transcript transcript(TranscriptDetailLevel::Expanded);
  transcript.add(Message{.role = Role::Thought, .text = "Initial thought"});
  EXPECT_TRUE(draw(transcript, 75).contains("• Initial thought"));
  ASSERT_TRUE(transcript.toggle_details_at(0, 0));
  EXPECT_TRUE(draw(transcript, 75).contains("+ Thinking(1)"));
  transcript.set_detail_level(TranscriptDetailLevel::Expanded);
  EXPECT_TRUE(draw(transcript, 75).contains("- Thinking(1)"));
  transcript.add(ToolCall{.tool_call_id = "read", .title = "Read", .kind = "read", .status = "completed"});
  EXPECT_TRUE(draw(transcript, 75).contains("- Read"));

  transcript.set_detail_level(TranscriptDetailLevel::Collapsed);
  EXPECT_TRUE(draw(transcript, 75).contains("+ Read"));
  ASSERT_TRUE(transcript.select_details());
  transcript.toggle_selected_details();
  EXPECT_TRUE(draw(transcript, 75).contains("- Read"));
  transcript.set_detail_level(TranscriptDetailLevel::Collapsed);
  EXPECT_FALSE(transcript.selecting_details());
  EXPECT_TRUE(draw(transcript, 75).contains("+ Read"));
}

TEST(Transcript, GlobalLevelsKeepConversationPositionAndFollowMode) {
  Transcript transcript;
  for (int i = 0; i < 12; ++i) {
    transcript.add(Message{.role = Role::Thought, .text = "Private reasoning"});
    transcript.add(ToolCall{.tool_call_id = std::to_string(i), .kind = "read", .status = "completed"});
    transcript.add(reply(std::to_string(i), "Reply number " + std::to_string(i)));
  }
  const auto history = draw(transcript, 85, 100);
  const auto position = history.find("Reply number 4");
  ASSERT_NE(position, std::string::npos);
  const auto row = std::ranges::count(std::string_view(history).substr(0, position), '\n');
  draw(transcript, 85, 7);
  transcript.scroll(-100);
  transcript.scroll(static_cast<int>(row));
  const auto top_line = [](const std::string& output) { return output.substr(0, output.find('\n')); };
  auto output = draw(transcript, 85, 7);
  EXPECT_TRUE(top_line(output).contains("Reply number 4")) << output;
  for (const auto level :
       {TranscriptDetailLevel::Compact, TranscriptDetailLevel::Expanded, TranscriptDetailLevel::Collapsed}) {
    transcript.set_detail_level(level);
    output = draw(transcript, 85, 7);
    EXPECT_TRUE(top_line(output).contains("Reply number 4")) << output;
    EXPECT_FALSE(transcript.following());
  }
  transcript.follow();
  transcript.set_detail_level(TranscriptDetailLevel::Compact);
  EXPECT_TRUE(draw(transcript, 85, 7).contains("Reply number 11"));
  transcript.add(reply("new", "A new reply"));
  EXPECT_TRUE(draw(transcript, 85, 7).contains("A new reply"));
  EXPECT_TRUE(transcript.following());
}

TEST(Transcript, StylesTheToolVerbAndResultSeparately) {
  using namespace ftxui;
  Transcript transcript;
  transcript.add(ToolCall{.tool_call_id = "write", .title = "Write '/tmp/test'", .kind = "write", .status = "completed"});
  const auto previous_palette = Terminal::ColorSupport();
  Terminal::SetColorSupport(Terminal::Palette16);
  const Color green = Color::GreenLight;
  const Color cyan = Color::CyanLight;
  const auto plain = screen_for(transcript, 45, 1);
  EXPECT_TRUE(transcript.select_details());
  const auto selected = screen_for(transcript, 45, 1);
  Terminal::SetColorSupport(previous_palette);

  EXPECT_NE(screen_text(plain).find("+ Write '/tmp/test'  ✓ completed"), std::string::npos);
  for (const auto* screen : {&plain, &selected}) {
    for (int x = 0; x <= 31; ++x) {
      const auto& cell = screen->CellAt(x, 0);
      const bool verb = x >= 2 && x < 7;
      const bool result = x >= 21;
      EXPECT_EQ(cell.foreground_color, verb ? Color::Default : result ? cyan : green);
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
  const Color cyan = Color::CyanLight;
  const struct {
    std::string_view status;
    std::string_view result;
    Color color;
  } cases[] = {
      {"exited (0)", "✓ exit 0", Color::GreenLight},
      {"exited (2)", "✗ exit 2", Color::RedLight},
      {"running", "… running", Color::YellowLight},
      {"cancelled", "× cancelled", Color::Default},
  };
  for (const auto& [status, result, foreground] : cases) {
    SCOPED_TRACE(status);
    Transcript transcript;
    transcript.add(ToolCall{.tool_call_id = "job",
                            .title = "build",
                            .status = std::string(status),
                            .source = acp::ActivityKind::Terminal});
    const auto wide = screen_for(transcript, 30, 1);
    EXPECT_NE(screen_text(wide).find(std::string("+ Run build  ") + std::string(result)), std::string::npos);
    EXPECT_EQ(wide.CellAt(0, 0).foreground_color, foreground);
    EXPECT_EQ(wide.CellAt(6, 0).foreground_color, foreground);
    EXPECT_EQ(wide.CellAt(12, 0).foreground_color, foreground);
    EXPECT_EQ(wide.CellAt(13, 0).foreground_color, cyan);

    const auto narrow = screen_for(transcript, 7, 1);
    EXPECT_EQ(narrow.CellAt(0, 0).foreground_color, foreground);
    EXPECT_EQ(narrow.CellAt(2, 0).foreground_color, cyan);
  }
  Terminal::SetColorSupport(previous_palette);
}

TEST(Transcript, PreservesExpansionWhileAnActivityStreamsAndLimitsItsInlineOutput) {
  Transcript transcript;
  auto terminal = ToolCall{.tool_call_id = "job", .title = "build", .source = acp::ActivityKind::Terminal};
  transcript.add(terminal);
  draw(transcript, 55);
  ASSERT_TRUE(transcript.toggle_details_at(0, 0));
  EXPECT_NE(draw(transcript, 55).find("- Run build  … running"), std::string::npos);
  for (int line = 1; line < 20; ++line) {
    transcript.add(acp::TerminalOutputChunk{"job", "output " + std::to_string(line) + "\n"});
  }
  terminal.status = "exited (0)";
  transcript.add(terminal);
  const auto streamed = draw(transcript, 55);
  EXPECT_NE(streamed.find("- Run build  ✓ exit 0"), std::string::npos);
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
  EXPECT_NE(screen_text(latest).find("+ Call Second heading"), std::string::npos);
  EXPECT_TRUE(latest.CellAt(0, 0).inverted);

  transcript.move_details(-1);
  const auto previous = screen_for(transcript, 45, 5);
  EXPECT_NE(previous.ToString().find("+ Thinking(1)"), std::string::npos);
  EXPECT_TRUE(previous.CellAt(0, 0).inverted);
  EXPECT_FALSE(previous.CellAt(0, 2).inverted);
  transcript.scroll(100);
  EXPECT_TRUE(draw(transcript, 45, 5).contains("seven"));
  EXPECT_TRUE(transcript.selecting_details());
  transcript.toggle_selected_details();
  EXPECT_TRUE(draw(transcript, 45, 5).contains("+ Thinking(1)"));
  transcript.toggle_selected_details();
  const auto expanded = draw(transcript, 45, 5);
  EXPECT_NE(expanded.find("- Thinking(1)"), std::string::npos);
  EXPECT_NE(expanded.find("+ Call Second heading"), std::string::npos);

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
  EXPECT_EQ(screen_for(transcript, 42, 5).CellAt(0, 3).character, "-");
  transcript.add(reply("reply", "\nseven\neight", true));
  EXPECT_EQ(screen_for(transcript, 42, 5).CellAt(0, 3).character, "-");
  ASSERT_TRUE(transcript.toggle_details_at(1, 3));
  EXPECT_EQ(screen_for(transcript, 42, 5).CellAt(0, 3).character, "+");

  transcript.follow();
  EXPECT_EQ(screen_for(transcript, 42, 5).CellAt(0, 4).character, "+");
}

TEST(Transcript, ShadesOnlyUserMessagesAndTheirSharedSeparatorsAcrossTheFullWidth) {
  using namespace ftxui;
  const auto previous_palette = Terminal::ColorSupport();
  Terminal::SetColorSupport(Terminal::Palette256);
  const Color gray = Color::Grey15;
  const Color white = Color::Grey93;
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
  Terminal::SetColorSupport(Terminal::Palette256);
  const Color gray = Color::Grey15;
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

TEST(Transcript, StylesCachedRowsForTheCurrentColorDepth) {
  using namespace ftxui;
  const auto previous_palette = Terminal::ColorSupport();
  Transcript transcript;
  transcript.add(Message{.role = Role::User, .text = "Prompt"});
  transcript.add(reply("reply", "Answer"));

  Terminal::SetColorSupport(Terminal::Palette256);
  const auto expected_text = draw(transcript, 20, 4);
  for (const auto palette : {Terminal::Palette16, Terminal::Palette1, Terminal::TrueColor}) {
    SCOPED_TRACE(palette);
    Terminal::SetColorSupport(palette);
    const auto screen = screen_for(transcript, 20, 4);
    const bool shaded = palette == Terminal::TrueColor;
    EXPECT_EQ(screen_text(screen), expected_text);
    EXPECT_EQ(screen.CellAt(0, 1).foreground_color, shaded ? Color(Color::Grey93) : Color::Default);
    EXPECT_EQ(screen.CellAt(19, 1).background_color, shaded ? Color(Color::Grey15) : Color::Default);
    EXPECT_EQ(screen.CellAt(0, 3).foreground_color, Color::Default);
    EXPECT_EQ(screen.CellAt(0, 3).background_color, Color::Default);
  }
  Terminal::SetColorSupport(previous_palette);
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
  EXPECT_EQ(screen_for(transcript, 38, 7, true).CellAt(0, 6).character, "+");
  EXPECT_FALSE(transcript.toggle_details_at(0, 0));
  ASSERT_TRUE(transcript.toggle_details_at(0, 6));
  EXPECT_EQ(screen_for(transcript, 38, 7, true).CellAt(0, 5).character, "-");
  EXPECT_EQ(screen_for(transcript, 38, 7).CellAt(0, 5).character, "-");
}

}  // namespace
}  // namespace mitten::tui
