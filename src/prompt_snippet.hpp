#pragma once

#include <expected>
#include <filesystem>
#include <map>
#include <string>

#include "elicitation.hpp"

namespace mitten {

using PromptSnippetFiles = std::map<std::string, std::filesystem::path, std::less<>>;

struct PromptSnippet {
  std::string text;
  acp_v1::ElicitationForm form;
};

std::expected<PromptSnippetFiles, std::string> list_prompt_snippets(const std::filesystem::path& directory);
std::expected<PromptSnippet, std::string> load_prompt_snippet(const std::filesystem::path& path);
std::expected<std::string, std::string> expand_prompt_snippet(const PromptSnippet& snippet,
                                                              const acp_v1::FormValues& values);

}  // namespace mitten
