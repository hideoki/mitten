#include "prompt_history.hpp"

#include <gtest/gtest.h>

namespace mitten {
namespace {

TEST(PromptHistory, RecallsPromptsInOrderAndRestoresTheDraftAndCursor) {
  PromptHistory history;
  history.submitted("oldest");
  history.submitted("newest\nsecond line");
  std::string draft = "α draft\nmore";
  int cursor = 2;

  ASSERT_TRUE(history.previous(draft, cursor));
  EXPECT_EQ(draft, "newest\nsecond line");
  EXPECT_EQ(cursor, static_cast<int>(draft.size()));
  ASSERT_TRUE(history.previous(draft, cursor));
  EXPECT_EQ(draft, "oldest");
  draft += " edited";
  ASSERT_TRUE(history.previous(draft, cursor));
  EXPECT_EQ(draft, "oldest edited");
  ASSERT_TRUE(history.next(draft, cursor));
  EXPECT_EQ(draft, "newest\nsecond line");
  ASSERT_TRUE(history.previous(draft, cursor));
  EXPECT_EQ(draft, "oldest");
  ASSERT_TRUE(history.next(draft, cursor));
  ASSERT_TRUE(history.next(draft, cursor));
  EXPECT_EQ(draft, "α draft\nmore");
  EXPECT_EQ(cursor, 2);
  EXPECT_FALSE(history.next(draft, cursor));
}

TEST(PromptHistory, LeavesLineMovementToTheEditorUntilHistoryIsAvailableOnTheFirstLine) {
  PromptHistory history;
  std::string draft = "one\ntwo";
  int cursor = 3;
  EXPECT_FALSE(history.previous(draft, cursor));

  history.submitted("previous prompt");
  cursor = 4;
  EXPECT_FALSE(history.previous(draft, cursor));
  EXPECT_FALSE(history.next(draft, cursor));
  EXPECT_EQ(draft, "one\ntwo");
  EXPECT_EQ(cursor, 4);

  cursor = 3;
  EXPECT_TRUE(history.previous(draft, cursor));
  EXPECT_EQ(draft, "previous prompt");
}

TEST(PromptHistory, SubmissionEndsBrowsingAndAttachmentOnlyPromptsDoNotCreateEntries) {
  PromptHistory history;
  history.submitted("last prompt");
  std::string draft = "unsent";
  int cursor = 0;
  ASSERT_TRUE(history.previous(draft, cursor));
  draft += " revised";
  history.submitted(draft);
  draft.clear();
  cursor = 0;

  EXPECT_FALSE(history.next(draft, cursor));
  ASSERT_TRUE(history.previous(draft, cursor));
  EXPECT_EQ(draft, "last prompt revised");
  history.submitted({});
  draft.clear();
  cursor = 0;
  EXPECT_FALSE(history.next(draft, cursor));
  ASSERT_TRUE(history.previous(draft, cursor));
  EXPECT_EQ(draft, "last prompt revised");
  ASSERT_TRUE(history.next(draft, cursor));
  EXPECT_TRUE(draft.empty());
  EXPECT_EQ(cursor, 0);
}

}  // namespace
}  // namespace mitten
