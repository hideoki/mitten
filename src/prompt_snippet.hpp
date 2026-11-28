#pragma once

#include <expected>
#include <filesystem>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <variant>

#include "elicitation.hpp"

namespace mitten::acp_v1 {
struct ConfigOption;
}

namespace mitten {

using PromptSnippetFiles = std::map<std::string, std::filesystem::path, std::less<>>;

struct PromptSnippet {
  std::string text;
  acp_v1::ElicitationForm form;
};

struct PromptSnippetContext {
  std::string_view agent_name{};
  std::string_view model_name{};
  std::string_view thought_level{};
  std::string_view preset_name{};
  std::string_view cwd{};
};

struct UsePresetSystemPrompt {};
struct OmitSystemPrompt {};
struct FilledPromptSnippet {
  PromptSnippet snippet;
  acp_v1::FormValues values;
};

using SystemPromptSelection = std::variant<UsePresetSystemPrompt, OmitSystemPrompt, FilledPromptSnippet>;

std::expected<PromptSnippetFiles, std::string> list_prompt_snippets(const std::filesystem::path& directory);
std::expected<PromptSnippet, std::string> load_prompt_snippet(const std::filesystem::path& path);
std::expected<PromptSnippet, std::string> load_named_prompt_snippet(const std::filesystem::path& directory,
                                                                    std::string_view name);
PromptSnippetContext prompt_snippet_context(std::string_view agent_name, std::string_view preset_name,
                                            std::string_view cwd, std::span<const acp_v1::ConfigOption> settings);
std::expected<std::string, std::string> expand_prompt_snippet(const PromptSnippet& snippet,
                                                              const PromptSnippetContext& context,
                                                              const acp_v1::FormValues& values = {});

}  // namespace mitten
