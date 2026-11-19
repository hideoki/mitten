#pragma once

#include <filesystem>

#include "acp_v1.hpp"

namespace mitten {

std::expected<acp_v1::Content, std::string> prepare_attachment(const std::filesystem::path& cwd,
                                                               const std::filesystem::path& file, bool embed_image);

}  // namespace mitten
