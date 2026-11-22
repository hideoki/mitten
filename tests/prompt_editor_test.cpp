#include "prompt_editor.hpp"

#include <gtest/gtest.h>

#include <filesystem>

namespace mitten {
namespace {

TEST(PromptEditor, LoadsMultilineTextAfterAnAtomicSave) {
  const auto edited = edit_prompt_in_editor("existing\ndraft\n", R"sh(
sh -c '
  test "$(cat "$1")" = "$(printf "existing\ndraft")" || exit 2
  printf "revised\n\n日本語\n" > "$1.new"
  mv "$1.new" "$1"
' fixture)sh");
  ASSERT_TRUE(edited) << edited.error();
  EXPECT_EQ(*edited, "revised\n\n日本語\n");
}

TEST(PromptEditor, RemovesTheTemporaryDirectoryAfterEditing) {
  const auto edited = edit_prompt_in_editor("", R"(sh -c 'printf "%s" "$1" > "$1"' fixture)");
  ASSERT_TRUE(edited) << edited.error();
  const std::filesystem::path file(*edited);
  ASSERT_EQ(file.filename(), "prompt.md");
  EXPECT_FALSE(std::filesystem::exists(file.parent_path()));
}

TEST(PromptEditor, AcceptsAnEmptyFileAndRejectsAnUnsuccessfulEditor) {
  const auto cleared = edit_prompt_in_editor("discard this", R"(sh -c ': > "$1"' fixture)");
  ASSERT_TRUE(cleared) << cleared.error();
  EXPECT_TRUE(cleared->empty());

  const auto failed = edit_prompt_in_editor("original", R"(sh -c ': > "$1"; exit 9' fixture)");
  ASSERT_FALSE(failed);
  EXPECT_EQ(failed.error(), "Prompt editor failed (exit 9).");
}

TEST(PromptEditor, RejectsMissingAndBinaryFiles) {
  EXPECT_FALSE(edit_prompt_in_editor("original", R"(sh -c 'rm "$1"' fixture)"));
  EXPECT_FALSE(edit_prompt_in_editor("original", R"(sh -c 'printf "\\000" > "$1"' fixture)"));
}

}  // namespace
}  // namespace mitten
