#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mitten {

struct MarkdownFileLink {
  std::string label;
  std::filesystem::path path;
  std::optional<unsigned> line;
  std::size_t offset;
};

std::vector<MarkdownFileLink> markdown_file_links(std::string_view text);

}  // namespace mitten
