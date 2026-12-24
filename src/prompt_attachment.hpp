#pragma once

#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "acp_types.hpp"

namespace mitten {

std::expected<std::string, std::string> format_file_mention(const std::filesystem::path& cwd, std::string_view path);
std::vector<acp::Content> prompt_with_file_mentions(const std::filesystem::path& cwd, std::string_view text);
std::expected<acp::Content, std::string> prepare_attachment(const std::filesystem::path& cwd,
                                                               const std::filesystem::path& file, bool embed_image);

}  // namespace mitten
