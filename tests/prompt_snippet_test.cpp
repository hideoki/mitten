#include "prompt_snippet.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <fstream>

#include "acp_types.hpp"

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
  const auto named = load_named_prompt_snippet(directory, "code review");
  ASSERT_TRUE(named) << named.error();
  EXPECT_EQ(named->text, "Markdown");
  EXPECT_FALSE(load_named_prompt_snippet(directory, "nested"));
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
  std::ofstream(path) << "Review {{file}} for {{ concern }}.\nStart with {{file}} using {{_model_name}}.\n";
  const auto snippet = load_prompt_snippet(path);
  ASSERT_TRUE(snippet) << snippet.error();
  ASSERT_EQ(snippet->form.fields.size(), 2u);
  EXPECT_EQ(snippet->form.fields[0].name, "file");
  EXPECT_EQ(snippet->form.fields[1].name, "concern");
  EXPECT_TRUE(snippet->form.fields[0].required);
  EXPECT_EQ(snippet->form.fields[1].type, acp::FormField::Type::Text);

  const PromptSnippetContext context{.model_name = "Garnet"};
  const auto expanded = expand_prompt_snippet(
      *snippet, context, {{"file", std::string("src/main.cpp")}, {"concern", std::string("{{file}}")}});
  ASSERT_TRUE(expanded) << expanded.error();
  EXPECT_EQ(*expanded, "Review src/main.cpp for {{file}}.\nStart with src/main.cpp using Garnet.\n");
  EXPECT_FALSE(expand_prompt_snippet(*snippet, context));
  EXPECT_FALSE(expand_prompt_snippet(*snippet, context, {{"file", std::string("src/main.cpp")}}));
  EXPECT_FALSE(expand_prompt_snippet(*snippet, context, {{"file", std::string("src/main.cpp")}, {"concern", true}}));
}

TEST_F(PromptSnippets, PreservesLiteralTextAndAcceptsAnExplicitEmptyValue) {
  const auto path = directory / "literal.txt";
  std::ofstream(path) << "{{ }} {{two words}} {{unterminated\n{{名前}}";
  const auto snippet = load_prompt_snippet(path);
  ASSERT_TRUE(snippet) << snippet.error();
  ASSERT_EQ(snippet->form.fields.size(), 1u);
  EXPECT_EQ(snippet->form.fields.front().name, "名前");

  const auto expanded = expand_prompt_snippet(*snippet, {}, {{"名前", std::string{}}});
  ASSERT_TRUE(expanded) << expanded.error();
  EXPECT_EQ(*expanded, "{{ }} {{two words}} {{unterminated\n");
}

TEST_F(PromptSnippets, ExpandsBuiltInsWithoutEditableFieldsOrOverrides) {
  const auto path = directory / "context.md";
  std::ofstream(path) << "{{_agent_name}}/{{_preset_name}} uses {{_model_name}} at {{_thought_level}} in {{ _cwd }}";
  const auto snippet = load_prompt_snippet(path);
  ASSERT_TRUE(snippet) << snippet.error();
  EXPECT_TRUE(snippet->form.fields.empty());
  const std::vector<acp::ConfigOption> settings{
      {.id = "engine",
       .name = "Model",
       .category = "model",
       .current = std::string("m1"),
       .choices = {{std::string("m1"), "Quartz", {}}}},
      {.id = "reasoning",
       .name = "Reasoning",
       .category = "thought_level",
       .current = std::string("deep"),
       .choices = {}},
  };
  const auto context = prompt_snippet_context("agent", "preset", "/test", settings);
  EXPECT_EQ(expand_prompt_snippet(*snippet, context), "agent/preset uses Quartz at deep in /test");
  EXPECT_FALSE(expand_prompt_snippet(*snippet, context, {{"_cwd", std::string("spoofed")}}));
}

TEST(ConfigOptionLookup, FallsBackToTheIdOfAnUncategorizedModelOrMode) {
  const auto option = [](std::string id, std::optional<std::string> category) {
    return acp::ConfigOption{.id = std::move(id),
                             .name = "Setting",
                             .category = std::move(category),
                             .current = std::string("m1"),
                             .choices = {}};
  };
  std::vector<acp::ConfigOption> settings{option("model", {}), option("mode", "other"), option("thought_level", {})};
  EXPECT_EQ(prompt_snippet_context("agent", "preset", "/test", settings).model_name, "m1");
  EXPECT_EQ(acp::find_config_option(settings, "model"), &settings[0]);
  EXPECT_EQ(acp::find_config_option(settings, "mode"), nullptr);
  EXPECT_EQ(acp::find_config_option(settings, "thought_level"), nullptr);
  // A declared category wins over an earlier matching ID.
  settings.push_back(option("engine", "model"));
  EXPECT_EQ(acp::find_config_option(settings, "model"), &settings.back());
}

TEST_F(PromptSnippets, ReportsUnknownAndUnavailableBuiltIns) {
  const auto path = directory / "reserved.txt";
  std::ofstream(path) << "Use {{_model}}.";
  const auto unknown = load_prompt_snippet(path);
  ASSERT_TRUE(unknown) << unknown.error();
  EXPECT_TRUE(unknown->form.fields.empty());
  const auto unknown_result = expand_prompt_snippet(*unknown, {});
  ASSERT_FALSE(unknown_result);
  EXPECT_EQ(unknown_result.error(), "Unknown built-in placeholder _model");

  std::ofstream(path) << "Use {{_model_name}}.";
  const auto unavailable = load_prompt_snippet(path);
  ASSERT_TRUE(unavailable) << unavailable.error();
  const auto unavailable_result = expand_prompt_snippet(*unavailable, {});
  ASSERT_FALSE(unavailable_result);
  EXPECT_EQ(unavailable_result.error(), "Built-in placeholder _model_name is unavailable");
}

TEST_F(PromptSnippets, RejectsBinaryFilesAndOversizedExpansions) {
  const auto path = directory / "big.txt";
  std::ofstream(path, std::ios::binary).write("a\0b", 3);
  EXPECT_FALSE(load_prompt_snippet(path));

  std::ofstream(path) << "{{name}}{{name}}";
  const auto snippet = load_prompt_snippet(path);
  ASSERT_TRUE(snippet) << snippet.error();
  EXPECT_FALSE(expand_prompt_snippet(*snippet, {}, {{"name", std::string(4 * 1024 * 1024 + 1, 'x')}}));
}

}  // namespace
}  // namespace mitten
