#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace mitten {

struct MarkdownFileTarget {
  std::filesystem::path path;
  std::optional<unsigned> line;
};

struct MarkdownLink {
  std::string label;
  std::variant<MarkdownFileTarget, std::string> target;
  std::size_t offset;
  bool image;
};

std::vector<MarkdownLink> markdown_links(std::string_view text);

}  // namespace mitten
