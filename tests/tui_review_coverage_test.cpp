#include <gtest/gtest.h>

#include "tui_view.hpp"

namespace mitten::tui {
namespace {

TEST(TuiReviewCoverage, ShortContentIsReviewedAtOnce) {
  ReviewCoverage review;
  review.update(70, 3, 5, 80, 24);
  EXPECT_TRUE(review.reviewed);
}

TEST(TuiReviewCoverage, ScrollingPageByPageCoversEveryRow) {
  ReviewCoverage review;
  review.update(70, 12, 5, 80, 24);
  EXPECT_FALSE(review.reviewed);
  review.top = 5;
  review.update(70, 12, 5, 80, 24);
  EXPECT_FALSE(review.reviewed);
  review.top = 7;
  review.update(70, 12, 5, 80, 24);
  EXPECT_TRUE(review.reviewed);
}

TEST(TuiReviewCoverage, JumpingPastUnrenderedRowsDoesNotCount) {
  ReviewCoverage review;
  review.update(70, 20, 5, 80, 24);
  review.top = 15;  // Several scroll events arrived before the next redraw.
  review.update(70, 20, 5, 80, 24);
  EXPECT_FALSE(review.reviewed);
  EXPECT_EQ(review.reviewed_rows, 5);
}

TEST(TuiReviewCoverage, LayoutChangeInvalidatesCoverage) {
  ReviewCoverage review;
  review.update(70, 8, 5, 80, 24);
  review.top = 3;
  review.update(70, 8, 5, 80, 24);
  ASSERT_TRUE(review.reviewed);
  review.update(70, 8, 5, 82, 24);  // Terminal resized.
  EXPECT_FALSE(review.reviewed);
  review.top = 0;
  review.update(70, 8, 5, 82, 24);
  review.top = 3;
  review.update(70, 8, 5, 82, 24);
  ASSERT_TRUE(review.reviewed);
  review.update(70, 9, 5, 82, 24);  // Content replaced.
  EXPECT_FALSE(review.reviewed);
}

TEST(TuiReviewCoverage, FramedContentWidthDiffersFromTerminalWidth) {
  ReviewCoverage review;
  review.update(76, 3, 5, 80, 24);  // Framed: content is four columns narrower.
  ASSERT_TRUE(review.reviewed);
  EXPECT_TRUE(review.matches_terminal(80, 24));
  EXPECT_FALSE(review.matches_terminal(76, 24));
  EXPECT_FALSE(review.matches_terminal(80, 25));
}

}  // namespace
}  // namespace mitten::tui
