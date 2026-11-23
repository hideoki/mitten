#include "prompt_attachment.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>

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
