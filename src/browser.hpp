#pragma once

#include <expected>
#include <span>
#include <string>

namespace mitten {

std::expected<void, std::string> open_browser(std::span<const std::string> opener, std::string url);

}  // namespace mitten
