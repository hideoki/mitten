#include "prompt_editor.hpp"

#include <gtest/gtest.h>

#include <array>
#include <filesystem>
#include <utility>

namespace mitten {
namespace {

std::expected<std::string, std::string> edit_with_script(std::string_view draft, std::string script) {
  const std::array args{std::string("/bin/sh"), std::string("-c"), std::move(script), std::string("fixture")};
  return edit_prompt_in_editor(draft, args);
}

TEST(PromptEditor, LoadsMultilineTextAfterAnAtomicSave) {
  const auto edited = edit_with_script("existing\ndraft\n", R"sh(
  test "$(cat "$1")" = "$(printf "existing\ndraft")" || exit 2
  printf "revised\n\n日本語\n" > "$1.new"
  mv "$1.new" "$1"
)sh");
  ASSERT_TRUE(edited) << edited.error();
  EXPECT_EQ(*edited, "revised\n\n日本語\n");
}

TEST(PromptEditor, RemovesTheTemporaryDirectoryAfterEditing) {
  const auto edited = edit_with_script("", R"(printf "%s" "$1" > "$1")");
  ASSERT_TRUE(edited) << edited.error();
  const std::filesystem::path file(*edited);
  ASSERT_EQ(file.filename(), "prompt.md");
  EXPECT_FALSE(std::filesystem::exists(file.parent_path()));
}

TEST(PromptEditor, AcceptsAnEmptyFileAndRejectsAnUnsuccessfulEditor) {
  const auto cleared = edit_with_script("discard this", R"(: > "$1")");
  ASSERT_TRUE(cleared) << cleared.error();
  EXPECT_TRUE(cleared->empty());

  const auto failed = edit_with_script("original", R"(: > "$1"; exit 9)");
  ASSERT_FALSE(failed);
  EXPECT_EQ(failed.error(), "Prompt editor failed (exit 9).");
}

TEST(PromptEditor, RejectsMissingAndBinaryFiles) {
  EXPECT_FALSE(edit_with_script("original", R"(rm "$1")"));
  EXPECT_FALSE(edit_with_script("original", R"(printf "\000" > "$1")"));
}

}  // namespace
}  // namespace mitten
