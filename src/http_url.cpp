#include "http_url.hpp"

#include <arpa/inet.h>

#include <algorithm>
#include <charconv>

namespace mitten {

std::optional<std::string> http_url_host(std::string_view url) {
  if ((!url.starts_with("https://") && !url.starts_with("http://")) ||
      std::ranges::any_of(url, [](unsigned char c) { return c <= 32 || c >= 127 || c == '\\'; })) {
    return {};
  }
  url.remove_prefix(url.find("://") + 3);
  const auto authority = url.substr(0, url.find_first_of("/?#"));
  if (authority.empty()) return {};
  auto host = authority;
  if (authority.starts_with('[')) {
    const auto end = authority.find(']');
    if (end == std::string_view::npos) return {};
    host = authority.substr(0, end + 1);
    in6_addr address{};
    const std::string literal(authority.substr(1, end - 1));
    if (inet_pton(AF_INET6, literal.c_str(), &address) != 1) return {};
  } else {
    host = authority.substr(0, authority.find(':'));
    if (host.empty() || !std::ranges::all_of(host, [](unsigned char c) {
          return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-';
        })) {
      return {};
    }
  }
  const auto suffix = authority.substr(host.size());
  if (!suffix.empty()) {
    if (!suffix.starts_with(':')) return {};
    unsigned port{};
    const auto [end, error] = std::from_chars(suffix.data() + 1, suffix.data() + suffix.size(), port);
    if (error != std::errc{} || end != suffix.data() + suffix.size() || port > 65535) return {};
  }
  return std::string(host);
}

}  // namespace mitten
