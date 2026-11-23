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

TEST(PromptHistory, SearchesSubstringsFromNewestToOldestAndKeepsTheSelectedPrompt) {
  PromptHistory history;
  std::string draft = "original draft";
  int cursor = 3;
  EXPECT_FALSE(history.search_previous(draft, cursor));
  history.submitted("old 東京 prompt\nsecond line");
  history.submitted("unrelated");
  history.submitted("new 東京 prompt");

  ASSERT_TRUE(history.search_previous(draft, cursor));
  history.search_edit("東京", draft, cursor);
  EXPECT_TRUE(history.search_matched());
  EXPECT_EQ(draft, "new 東京 prompt");
  ASSERT_TRUE(history.search_previous(draft, cursor));
  EXPECT_EQ(draft, "old 東京 prompt\nsecond line");
  ASSERT_TRUE(history.search_previous(draft, cursor));
  EXPECT_EQ(draft, "old 東京 prompt\nsecond line");

  history.finish_search(true, draft, cursor);
  EXPECT_FALSE(history.searching());
  EXPECT_EQ(draft, "old 東京 prompt\nsecond line");
  EXPECT_EQ(cursor, static_cast<int>(draft.size()));
}

TEST(PromptHistory, CancellingSearchRestoresTheDraftCursorAndHistoryNavigation) {
  PromptHistory history;
  history.submitted("example");
  std::string draft = "unsent\nα text";
  int cursor = 9;

  ASSERT_TRUE(history.search_previous(draft, cursor));
  history.search_edit("missing", draft, cursor);
  EXPECT_FALSE(history.search_matched());
  EXPECT_EQ(draft, "unsent\nα text");
  EXPECT_EQ(cursor, 9);
  history.search_edit("amp", draft, cursor);
  EXPECT_EQ(draft, "example");
  history.finish_search(false, draft, cursor);
  EXPECT_EQ(draft, "unsent\nα text");
  EXPECT_EQ(cursor, 9);

  cursor = 2;
  ASSERT_TRUE(history.previous(draft, cursor));
  ASSERT_TRUE(history.search_previous(draft, cursor));
  history.search_edit("missing", draft, cursor);
  history.finish_search(true, draft, cursor);
  ASSERT_TRUE(history.next(draft, cursor));
  EXPECT_EQ(draft, "unsent\nα text");
  EXPECT_EQ(cursor, 2);
}

}  // namespace
}  // namespace mitten
