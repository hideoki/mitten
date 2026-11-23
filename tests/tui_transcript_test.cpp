#include "tui_transcript.hpp"

#include <gtest/gtest.h>

#include <ftxui/screen/cell.hpp>

namespace mitten::tui {
namespace {

using acp_v1::Message;
using acp_v1::ToolCall;
using Role = Message::Role;

ftxui::Screen screen_for(Transcript& transcript, int width, int height) {
  ftxui::Screen screen(width, height);
  ftxui::Render(screen, transcript.render(width, height));
  return screen;
}

std::string draw(Transcript& transcript, int width, int height = 25) {
  return screen_for(transcript, width, height).ToString();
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
  EXPECT_NE(draw(transcript, 48).find("▸ ctest --output-on-failure  … running"), std::string::npos);

  auto completed = execute;
  completed.status = "completed";
  completed.raw_output = rpc::Raw{R"({"exitCode":0})"};
  transcript.add(std::move(completed));
  transcript.add(ToolCall{.tool_call_id = "job",
                          .title = "cmake --build a-very-long-build-directory",
                          .status = "exited (2)",
                          .source = acp_v1::ActivityKind::Terminal});
  transcript.add(acp_v1::Compaction{"context", "failed", {}, "Could not compact the session"});
  const auto output = draw(transcript, 38);
  EXPECT_NE(output.find("▸ ctest --output-on-failure  ✓ exit 0"), std::string::npos);
  EXPECT_NE(output.find("▸ cmake --build a-very-long…  ✗ exit 2"), std::string::npos);
  EXPECT_NE(output.find("▸ Context compaction  ✗ failed"), std::string::npos);
  EXPECT_EQ(output.find("Could not compact"), std::string::npos);
  ASSERT_TRUE(transcript.toggle_details_at(0, 4));
  EXPECT_NE(draw(transcript, 38).find("    Could not compact the session"), std::string::npos);
}

TEST(Transcript, PreservesExpansionWhileAnActivityStreamsAndLimitsItsInlineOutput) {
  Transcript transcript;
  auto terminal = ToolCall{.tool_call_id = "job", .title = "build", .source = acp_v1::ActivityKind::Terminal};
  transcript.add(terminal);
  draw(transcript, 55);
  ASSERT_TRUE(transcript.toggle_details_at(0, 0));
  EXPECT_NE(draw(transcript, 55).find("▾ build  … running"), std::string::npos);
  for (int line = 1; line < 20; ++line) {
    transcript.add(acp_v1::TerminalOutputChunk{"job", "output " + std::to_string(line) + "\n"});
  }
  terminal.status = "exited (0)";
  transcript.add(terminal);
  const auto streamed = draw(transcript, 55);
  EXPECT_NE(streamed.find("▾ build  ✓ exit 0"), std::string::npos);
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
  EXPECT_NE(latest.ToString().find("▸ Second heading"), std::string::npos);
  EXPECT_TRUE(latest.CellAt(0, 0).inverted);

  transcript.move_details(-1);
  const auto previous = screen_for(transcript, 45, 5);
  EXPECT_NE(previous.ToString().find("▸ Thinking(1)"), std::string::npos);
  EXPECT_TRUE(previous.CellAt(0, 0).inverted);
  EXPECT_FALSE(previous.CellAt(0, 2).inverted);
  transcript.toggle_selected_details();
  const auto expanded = draw(transcript, 45, 5);
  EXPECT_NE(expanded.find("▾ Thinking(1)"), std::string::npos);
  EXPECT_NE(expanded.find("▸ Second heading"), std::string::npos);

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

}  // namespace
}  // namespace mitten::tui
