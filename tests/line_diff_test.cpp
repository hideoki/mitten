#include "line_diff.hpp"

#include <gtest/gtest.h>

namespace mitten {
namespace {

TEST(LineDiff, DistinguishesAddingAndRemovingTheFinalNewline) {
  for (const bool adding : {true, false}) {
    const std::string_view before = adding ? "same\nlast" : "same\nlast\n";
    const std::string_view after = adding ? "same\nlast\n" : "same\nlast";
    const auto result = line_diff(before, after);
    ASSERT_TRUE(result);
    ASSERT_EQ(result->size(), 3);
    EXPECT_EQ((*result)[0].kind, DiffLine::Kind::Context);
    EXPECT_EQ((*result)[1].kind, DiffLine::Kind::Removed);
    EXPECT_EQ((*result)[1].text, before.substr(5));
    EXPECT_EQ((*result)[2].kind, DiffLine::Kind::Added);
    EXPECT_EQ((*result)[2].text, after.substr(5));
  }
}

TEST(LineDiff, HandlesEmptyFilesAndFallsBackForLargeComparisons) {
  EXPECT_TRUE(line_diff("", "")->empty());
  const auto added = line_diff("", "\n");
  ASSERT_TRUE(added);
  ASSERT_EQ(added->size(), 1);
  EXPECT_EQ(added->front().kind, DiffLine::Kind::Added);
  EXPECT_EQ(added->front().text, "\n");
  const std::string large(1000, '\n');
  EXPECT_FALSE(line_diff(large, large));
}

}  // namespace
}  // namespace mitten
