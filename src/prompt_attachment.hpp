#pragma once

#include <expected>
#include <filesystem>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "acp_types.hpp"

namespace mitten {

std::vector<std::string> complete_attachment_path(const std::filesystem::path& cwd, std::string_view query,
                                                  std::stop_token stop = {});
std::expected<std::string, std::string> format_file_mention(const std::filesystem::path& cwd, std::string_view path);
std::vector<acp_v1::Content> prompt_with_file_mentions(const std::filesystem::path& cwd, std::string_view text);
std::expected<acp_v1::Content, std::string> prepare_attachment(const std::filesystem::path& cwd,
                                                               const std::filesystem::path& file, bool embed_image);

}  // namespace mitten
