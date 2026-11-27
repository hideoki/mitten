#include "prompt_attachment.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <utility>

namespace mitten {
namespace {

std::string file_uri(const std::filesystem::path& path) {
  constexpr std::string_view hex = "0123456789ABCDEF";
  std::string uri = "file://";
  for (const unsigned char c : path.native()) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
        std::string_view{"/-._~"}.contains(c)) {
      uri += static_cast<char>(c);
    } else {
      uri += '%';
      uri += hex[c >> 4];
      uri += hex[c & 15];
    }
  }
  return uri;
}

std::optional<acp_v1::Content> file_reference(const std::filesystem::path& cwd, std::string_view value) {
  if (value.empty() || std::ranges::any_of(value, [](unsigned char ch) { return ch < 32 || ch == 127; })) return {};
  std::error_code error;
  const auto path = std::filesystem::canonical(cwd / std::filesystem::path(value), error);
  if (error) return {};
  const auto status = std::filesystem::status(path, error);
  if (error || (!std::filesystem::is_regular_file(status) && !std::filesystem::is_directory(status))) return {};
  auto uri = file_uri(path);
  if (std::filesystem::is_directory(status) && !uri.ends_with('/')) uri += '/';
  return acp_v1::Content{.type = "resource_link",
                         .text = {},
                         .uri = std::move(uri),
                         .name = path.has_filename() ? path.filename().string() : path.string()};
}

std::string_view image_mime_type(const std::filesystem::path& path) {
  auto extension = path.extension().string();
  std::ranges::transform(extension, extension.begin(), [](unsigned char c) { return std::tolower(c); });
  if (extension == ".png") return "image/png";
  if (extension == ".jpg" || extension == ".jpeg") return "image/jpeg";
  if (extension == ".gif") return "image/gif";
  if (extension == ".webp") return "image/webp";
  return {};
}

std::string base64(std::string_view bytes) {
  constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string result;
  result.reserve((bytes.size() + 2) / 3 * 4);
  for (std::size_t i = 0; i < bytes.size(); i += 3) {
    const bool second = i + 1 < bytes.size();
    const bool third = i + 2 < bytes.size();
    const unsigned a = static_cast<unsigned char>(bytes[i]);
    const unsigned b = second ? static_cast<unsigned char>(bytes[i + 1]) : 0;
    const unsigned c = third ? static_cast<unsigned char>(bytes[i + 2]) : 0;
    result += alphabet[a >> 2];
    result += alphabet[((a & 3) << 4) | (b >> 4)];
    result += second ? alphabet[((b & 15) << 2) | (c >> 6)] : '=';
    result += third ? alphabet[c & 63] : '=';
  }
  return result;
}

}  // namespace

std::vector<std::string> complete_attachment_path(const std::filesystem::path& cwd, std::string_view query,
                                                  std::stop_token stop) {
  if (query.contains('\0')) return {};

  const auto slash = query.rfind('/');
  const auto name_start = slash == std::string_view::npos ? 0 : slash + 1;
  const auto directory = query.substr(0, name_start);
  const auto prefix = query.substr(name_start);
  std::vector<std::string> matches;
  std::error_code error;
  auto entry = std::filesystem::directory_iterator(cwd / std::filesystem::path(directory), error);
  for (; !error && !stop.stop_requested() && entry != std::filesystem::directory_iterator{}; entry.increment(error)) {
    const auto name = entry->path().filename().string();
    if (!name.starts_with(prefix) || (name.starts_with('.') && !prefix.starts_with('.'))) continue;

    std::error_code status_error;
    const auto status = entry->status(status_error);
    if (status_error) continue;
    if (std::filesystem::is_directory(status)) {
      matches.push_back(std::string(directory) + name + '/');
    } else if (std::filesystem::is_regular_file(status)) {
      matches.push_back(std::string(directory) + name);
    }
  }
  std::ranges::sort(matches);
  return matches;
}

std::expected<std::string, std::string> format_file_mention(const std::filesystem::path& cwd, std::string_view path) {
  if (!file_reference(cwd, path)) return std::unexpected("Could not find a file or directory at " + std::string(path));
  std::ostringstream mention;
  mention << '@' << std::quoted(path);
  return mention.str();
}

std::vector<acp_v1::Content> prompt_with_file_mentions(const std::filesystem::path& cwd, std::string_view text) {
  std::vector<acp_v1::Content> blocks;
  std::size_t segment = 0;
  std::size_t search = 0;
  while (true) {
    const auto at = text.find("@\"", search);
    if (at == text.npos) break;
    search = at + 2;
    if (at > 0 && !std::string_view(" \t\r\n").contains(text[at - 1])) continue;
    std::string path;
    for (auto pos = at + 2; pos < text.size() && text[pos] != '\n' && text[pos] != '\r'; ++pos) {
      if (text[pos] == '"') {
        if (auto link = file_reference(cwd, path)) {
          // Keep the visible path in text for agents that consume only text blocks.
          blocks.push_back({.type = "text", .text = std::string(text.substr(segment, pos + 1 - segment)), .uri = {}});
          blocks.push_back(std::move(*link));
          segment = pos + 1;
          search = segment;
        }
        break;
      }
      if (text[pos] == '\\' && pos + 1 < text.size() && (text[pos + 1] == '\\' || text[pos + 1] == '"')) ++pos;
      path += text[pos];
    }
  }
  if (segment < text.size() || blocks.empty()) {
    blocks.push_back({.type = "text", .text = std::string(text.substr(segment)), .uri = {}});
  }
  return blocks;
}

std::expected<acp_v1::Content, std::string> prepare_attachment(const std::filesystem::path& cwd,
                                                               const std::filesystem::path& file, bool embed_image) {
  if (file.empty() || file.native().contains('\0')) {
    return std::unexpected("Enter a path to a file.");
  }
  std::error_code error;
  const auto path = std::filesystem::canonical(cwd / file, error);
  if (error || !std::filesystem::is_regular_file(path, error)) {
    return std::unexpected("Could not find a regular file at " + file.string());
  }

  const auto mime_type = image_mime_type(path);
  if (!embed_image || mime_type.empty()) {
    return acp_v1::Content{
        .type = "resource_link", .text = {}, .uri = file_uri(path), .name = path.filename().string()};
  }

  constexpr std::uintmax_t MAX_IMAGE_FILE_BYTES = 4 * 1024 * 1024;
  const auto size = std::filesystem::file_size(path, error);
  if (error || size == 0 || size > MAX_IMAGE_FILE_BYTES) {
    return std::unexpected("Attached images must be readable and between 1 byte and 4 MiB.");
  }
  std::ifstream input(path, std::ios::binary);
  std::string bytes(static_cast<std::size_t>(size), '\0');
  if (!input.read(bytes.data(), static_cast<std::streamsize>(bytes.size())) || input.peek() != EOF) {
    return std::unexpected("Could not read the complete image at " + file.string());
  }
  return acp_v1::Content{
      .type = "image", .text = {}, .uri = file_uri(path), .mime_type = std::string(mime_type), .data = base64(bytes)};
}

}  // namespace mitten
