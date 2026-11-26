#include "prompt_history.hpp"

#include <gtest/gtest.h>

#include <fstream>

#include "prompt_archive.hpp"

namespace mitten {
namespace {

class PromptArchiveTest : public testing::Test {
protected:
  void SetUp() override {
    auto pattern = (std::filesystem::temp_directory_path() / "mitten-history.XXXXXX").string();
    ASSERT_NE(mkdtemp(pattern.data()), nullptr);
    temporary_ = pattern;
    state_ = temporary_ / "state";
  }

  void TearDown() override {
    if (!temporary_.empty()) std::filesystem::remove_all(temporary_);
  }

  std::filesystem::path temporary_;
  std::filesystem::path state_;
};

TEST_F(PromptArchiveTest, RetainsOnlyRecentPromptsWithinBothLimits) {
  const PromptArchive archive(state_);
  ASSERT_TRUE(archive.record("seed"));
  const auto file = state_ / "prompt-history.json";
  {
    std::ofstream entries(file);
    entries << "[";
    for (int i = 0; i < 500; ++i) entries << (i == 0 ? "" : ",") << '"' << i << '"';
    entries << "]";
  }
  ASSERT_TRUE(archive.record("new"));
  auto entries = archive.load();
  ASSERT_TRUE(entries);
  ASSERT_EQ(entries->size(), 500);
  EXPECT_EQ(entries->front(), "1");
  EXPECT_EQ(entries->back(), "new");
  for (char letter = 'a'; letter <= 'i'; ++letter) ASSERT_TRUE(archive.record(std::string(32 * 1024, letter)));
  ASSERT_TRUE(archive.record(std::string(32 * 1024 + 1, 'z')));
  entries = archive.load();
  ASSERT_TRUE(entries);
  ASSERT_EQ(entries->size(), 8);
  EXPECT_EQ(entries->front().front(), 'b');
  EXPECT_EQ(entries->back().front(), 'i');
}

TEST_F(PromptArchiveTest, RefusesInsecureFilesAndDoesNotFollowSymlinks) {
  namespace fs = std::filesystem;
  const PromptArchive archive(state_);
  ASSERT_TRUE(archive.record("private"));
  const auto file = state_ / "prompt-history.json";
  fs::permissions(file, fs::perms::group_read, fs::perm_options::add);
  EXPECT_FALSE(archive.load());
  EXPECT_FALSE(archive.record("another"));
  ASSERT_TRUE(archive.clear());

  const auto target = temporary_ / "outside";
  std::ofstream(target) << "shared";
  fs::create_symlink(target, file);
  EXPECT_FALSE(archive.load());
  EXPECT_FALSE(archive.record("another"));
  ASSERT_TRUE(archive.clear());
  EXPECT_TRUE(fs::exists(target));
}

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
