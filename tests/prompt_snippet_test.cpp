#include "prompt_snippet.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <fstream>

namespace mitten {
namespace {

class PromptSnippets : public testing::Test {
protected:
  void SetUp() override {
    auto temporary = (std::filesystem::temp_directory_path() / "mitten-snippets.XXXXXX").string();
    ASSERT_NE(mkdtemp(temporary.data()), nullptr);
    directory = temporary;
  }

  void TearDown() override {
    std::error_code error;
    std::filesystem::remove_all(directory, error);
  }

  std::filesystem::path directory;
};

TEST_F(PromptSnippets, FindsRegularMarkdownAndTextFilesByStem) {
  std::ofstream(directory / "code review.md") << "Markdown";
  std::ofstream(directory / "code review.txt") << "Text";
  std::ofstream(directory / "fix.test.txt") << "Fix";
  std::ofstream(directory / "ignore.json") << "{}";
  std::filesystem::create_directory(directory / "nested.md");
  std::ofstream(directory / "nested.md" / "nested.txt") << "Nested";

  const auto files = list_prompt_snippets(directory);
  ASSERT_TRUE(files) << files.error();
  EXPECT_EQ(*files, (PromptSnippetFiles{
                        {"code review", directory / "code review.md"},
                        {"fix.test", directory / "fix.test.txt"},
                    }));
}

TEST_F(PromptSnippets, TreatsAMissingDirectoryAsEmptyAndReportsInvalidPaths) {
  const auto missing = list_prompt_snippets(directory / "missing");
  ASSERT_TRUE(missing) << missing.error();
  EXPECT_TRUE(missing->empty());

  const auto path = directory / "file.txt";
  std::ofstream(path) << "Text";
  EXPECT_FALSE(list_prompt_snippets(path));
  EXPECT_FALSE(load_prompt_snippet(directory / "missing.txt"));
}

TEST_F(PromptSnippets, AsksOncePerNameInFirstOccurrenceOrder) {
  const auto path = directory / "review.md";
  std::ofstream(path) << "Review {{file}} for {{ concern }}.\nStart with {{file}} using {{_model}}.\n";
  const auto snippet = load_prompt_snippet(path);
  ASSERT_TRUE(snippet) << snippet.error();
  ASSERT_EQ(snippet->form.fields.size(), 2u);
  EXPECT_EQ(snippet->form.fields[0].name, "file");
  EXPECT_EQ(snippet->form.fields[1].name, "concern");
  EXPECT_TRUE(snippet->form.fields[0].required);
  EXPECT_EQ(snippet->form.fields[1].type, acp_v1::FormField::Type::Text);

  const auto expanded =
      expand_prompt_snippet(*snippet, {{"file", std::string("src/main.cpp")}, {"concern", std::string("{{file}}")}});
  ASSERT_TRUE(expanded) << expanded.error();
  EXPECT_EQ(*expanded, "Review src/main.cpp for {{file}}.\nStart with src/main.cpp using {{_model}}.\n");
  EXPECT_FALSE(expand_prompt_snippet(*snippet, {{"file", std::string("src/main.cpp")}}));
  EXPECT_FALSE(expand_prompt_snippet(*snippet, {{"file", std::string("src/main.cpp")}, {"concern", true}}));
}

TEST_F(PromptSnippets, PreservesReservedAndLiteralTextAndAcceptsAnExplicitEmptyValue) {
  const auto path = directory / "literal.txt";
  std::ofstream(path) << "{{_model}} {{ }} {{two words}} {{unterminated\n{{名前}}";
  const auto snippet = load_prompt_snippet(path);
  ASSERT_TRUE(snippet) << snippet.error();
  ASSERT_EQ(snippet->form.fields.size(), 1u);
  EXPECT_EQ(snippet->form.fields.front().name, "名前");

  const auto expanded = expand_prompt_snippet(*snippet, {{"名前", std::string{}}});
  ASSERT_TRUE(expanded) << expanded.error();
  EXPECT_EQ(*expanded, "{{_model}} {{ }} {{two words}} {{unterminated\n");

  std::ofstream(path) << "Use {{_model}}.";
  const auto reserved_only = load_prompt_snippet(path);
  ASSERT_TRUE(reserved_only) << reserved_only.error();
  EXPECT_TRUE(reserved_only->form.fields.empty());
  EXPECT_EQ(expand_prompt_snippet(*reserved_only, {}).value(), "Use {{_model}}.");
}

TEST_F(PromptSnippets, RejectsBinaryFilesAndOversizedExpansions) {
  const auto path = directory / "big.txt";
  std::ofstream(path, std::ios::binary).write("a\0b", 3);
  EXPECT_FALSE(load_prompt_snippet(path));

  std::ofstream(path) << "{{name}}{{name}}";
  const auto snippet = load_prompt_snippet(path);
  ASSERT_TRUE(snippet) << snippet.error();
  EXPECT_FALSE(expand_prompt_snippet(*snippet, {{"name", std::string(4 * 1024 * 1024 + 1, 'x')}}));
}

}  // namespace
}  // namespace mitten
