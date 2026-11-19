#include "line_diff.hpp"

#include <algorithm>

namespace mitten {
namespace {

std::vector<std::string_view> split_lines(std::string_view text) {
  std::vector<std::string_view> lines;
  while (!text.empty()) {
    const auto newline = text.find('\n');
    const auto length = newline == text.npos ? text.size() : newline + 1;
    lines.push_back(text.substr(0, length));
    text.remove_prefix(length);
  }
  return lines;
}

}  // namespace

std::optional<std::vector<DiffLine>> line_diff(std::string_view before, std::string_view after) {
  const auto old_lines = split_lines(before);
  const auto new_lines = split_lines(after);
  const std::size_t stride = new_lines.size() + 1;
  constexpr std::size_t MAX_DIFF_CELLS = 1'000'000;
  if (old_lines.size() + 1 > MAX_DIFF_CELLS / stride) return {};

  std::vector<unsigned> lengths((old_lines.size() + 1) * stride);
  const auto length = [&](std::size_t old_line, std::size_t new_line) -> unsigned& {
    return lengths[old_line * stride + new_line];
  };
  for (std::size_t i = old_lines.size(); i > 0; --i) {
    for (std::size_t j = new_lines.size(); j > 0; --j) {
      length(i - 1, j - 1) =
          old_lines[i - 1] == new_lines[j - 1] ? 1 + length(i, j) : std::max(length(i, j - 1), length(i - 1, j));
    }
  }
  std::vector<DiffLine> result;
  for (std::size_t i = 0, j = 0; i < old_lines.size() || j < new_lines.size();) {
    if (i < old_lines.size() && j < new_lines.size() && old_lines[i] == new_lines[j]) {
      result.push_back({DiffLine::Kind::Context, old_lines[i++]});
      ++j;
    } else if (i < old_lines.size() && (j == new_lines.size() || length(i + 1, j) >= length(i, j + 1))) {
      result.push_back({DiffLine::Kind::Removed, old_lines[i++]});
    } else {
      result.push_back({DiffLine::Kind::Added, new_lines[j++]});
    }
  }
  return result;
}

}  // namespace mitten
