#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace mitten {

std::string abbreviate_home(std::string_view directory, std::string_view home);
std::string git_branch(const std::filesystem::path& directory);

}  // namespace mitten
