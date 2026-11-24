#include <gtest/gtest.h>

#include "vi_prompt.hpp"

namespace mitten {
namespace {

TEST(ViPrompt, SwitchesBetweenInsertAndNormalAtUtf8Boundaries) {
  ViPrompt vi;
  std::string draft = "a猫";
  int cursor = static_cast<int>(draft.size());
  EXPECT_TRUE(vi.inserting());
  vi.escape(draft, cursor);
  EXPECT_FALSE(vi.inserting());
  EXPECT_EQ(cursor, 1);
  vi.command('l', draft, cursor);
  EXPECT_EQ(cursor, 1);
  vi.command('x', draft, cursor);
  EXPECT_EQ(draft, "a");
  EXPECT_EQ(cursor, 0);
  vi.command('p', draft, cursor);
  EXPECT_EQ(draft, "a猫");
  vi.command('a', draft, cursor);
  EXPECT_TRUE(vi.inserting());
  EXPECT_EQ(cursor, static_cast<int>(draft.size()));
}

TEST(ViPrompt, EditsAndYanksWholeLinesIncludingTheLastLine) {
  ViPrompt vi;
  std::string draft = "first\nsecond";
  int cursor = 6;
  vi.escape(draft, cursor);
  vi.command('d', draft, cursor);
  vi.command('d', draft, cursor);
  EXPECT_EQ(draft, "first");
  EXPECT_EQ(cursor, 0);
  vi.command('p', draft, cursor);
  EXPECT_EQ(draft, "first\nsecond");
  EXPECT_EQ(cursor, 6);
  vi.command('y', draft, cursor);
  vi.command('y', draft, cursor);
  vi.command('P', draft, cursor);
  EXPECT_EQ(draft, "first\nsecond\nsecond");
  vi.command('O', draft, cursor);
  EXPECT_TRUE(vi.inserting());
  EXPECT_EQ(draft, "first\n\nsecond\nsecond");
  EXPECT_EQ(cursor, 6);
}

TEST(ViPrompt, CancelsAnOperatorAndMovesByWordsAndPunctuation) {
  ViPrompt vi;
  std::string draft = "alpha, beta";
  int cursor = 0;
  vi.escape(draft, cursor);
  vi.command('d', draft, cursor);
  vi.escape(draft, cursor);
  vi.command('w', draft, cursor);
  EXPECT_EQ(cursor, 5);
  EXPECT_EQ(draft, "alpha, beta");
  vi.command('w', draft, cursor);
  EXPECT_EQ(cursor, 7);
  vi.command('d', draft, cursor);
  vi.command('b', draft, cursor);
  EXPECT_EQ(draft, "alphabeta");
  vi.command('$', draft, cursor);
  EXPECT_EQ(cursor, 8);
  vi.reset();
  EXPECT_TRUE(vi.inserting());
}

}  // namespace
}  // namespace mitten
