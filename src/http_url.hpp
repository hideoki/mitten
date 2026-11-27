#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace mitten {

std::optional<std::string> http_url_host(std::string_view url);

}  // namespace mitten
