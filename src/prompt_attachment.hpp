#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "acp_v1.hpp"

namespace mitten {

std::vector<std::string> complete_attachment_path(const std::filesystem::path& cwd, std::string_view query);
std::expected<acp_v1::Content, std::string> prepare_attachment(const std::filesystem::path& cwd,
                                                               const std::filesystem::path& file, bool embed_image);

}  // namespace mitten
