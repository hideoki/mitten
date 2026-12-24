#pragma once

#include <charconv>
#include <optional>
#include <string>
#include <string_view>

namespace mitten {

inline std::optional<std::string> decode_uri_path(std::string_view path) {
  std::string decoded;
  decoded.reserve(path.size());
  for (std::size_t index = 0; index < path.size(); ++index) {
    unsigned char byte = path[index];
    if (byte == '%' && path.size() - index >= 3) {
      unsigned value = 0;
      const auto end = path.data() + index + 3;
      const auto [next, error] = std::from_chars(end - 2, end, value, 16);
      if (error == std::errc{} && next == end) {
        byte = static_cast<unsigned char>(value);
        index += 2;
      }
    }
    if (byte < 32 || byte == 127) return std::nullopt;
    decoded.push_back(static_cast<char>(byte));
  }
  return decoded;
}

}  // namespace mitten
