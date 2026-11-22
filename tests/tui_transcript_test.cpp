#include "tui_transcript.hpp"

#include <gtest/gtest.h>

namespace mitten::tui {
namespace {

using acp_v1::Message;
using Role = Message::Role;

std::string draw(Transcript& transcript, int width, int height = 25) {
  ftxui::Screen screen(width, height);
  ftxui::Render(screen, transcript.render(width, height));
  return screen.ToString();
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

}  // namespace
}  // namespace mitten::tui
