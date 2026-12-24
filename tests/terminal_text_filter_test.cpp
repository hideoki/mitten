#include "terminal_text_filter.hpp"

#include <gtest/gtest.h>

namespace mitten {
namespace {

using namespace std::string_view_literals;

TEST(TerminalTextFilter, PreservesTextAndDropsOtherControlBytes) {
  TerminalTextFilter filter;
  EXPECT_EQ(filter.consume("plain text\t日本\n"), "plain text\t日本\n");
  EXPECT_EQ(filter.consume("a\0\a\b\r\x7f \x80\xff"sv), "a \x80\xff");
  EXPECT_EQ(filter.consume(""), "");
}

TEST(TerminalTextFilter, FiltersSequencesAcrossEveryChunkSplit) {
  struct Example {
    std::string_view bytes;
    std::string_view text;
  };
  const Example examples[] = {
      {"before\x1b[31;1m日本\x1b[0m\r\nafter", "before日本\nafter"},
      {"a\x1b[12\x1b[3~b\x1b(0c\x1b(\x1b)Bd\x1bMe", "abcde"},
      {"a\x1b]hidden\ab\x1bPhidden\x1b\\c\x1b^hidden\x1b\\d"
       "\x1b_hidden\x1b\\e\x1bXhidden\x1b\\f",
       "abcdef"},
      {"a\x1b\x1b]hidden\x1b?hidden\x1b\x1b\\b\x1b]hidden\x1b\ac", "abc"},
  };

  for (const auto& [bytes, expected] : examples) {
    SCOPED_TRACE(::testing::PrintToString(bytes));
    for (std::size_t split = 0; split <= bytes.size(); ++split) {
      SCOPED_TRACE(split);
      TerminalTextFilter filter;
      auto text = filter.consume(bytes.substr(0, split));
      EXPECT_EQ(filter.consume(""), "");
      text += filter.consume(bytes.substr(split));
      EXPECT_EQ(text, expected);
    }

    TerminalTextFilter filter;
    std::string text;
    for (std::size_t offset = 0; offset < bytes.size(); ++offset) text += filter.consume(bytes.substr(offset, 1));
    EXPECT_EQ(text, expected);
  }
}

TEST(TerminalTextFilter, ResetDiscardsAnUnfinishedSequence) {
  for (const auto bytes : {"\x1b", "\x1b[12;", "\x1b(", "\x1b]hidden", "\x1b]hidden\x1b"}) {
    SCOPED_TRACE(::testing::PrintToString(bytes));
    TerminalTextFilter filter;
    EXPECT_EQ(filter.consume(bytes), "");
    filter.reset();
    EXPECT_EQ(filter.consume("fresh text"), "fresh text");
  }
}

}  // namespace
}  // namespace mitten
