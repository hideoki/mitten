#pragma once

#include <optional>
#include <string_view>
#include <vector>

namespace mitten {

struct DiffLine {
  enum class Kind { Context, Removed, Added };
  Kind kind;
  std::string_view text;
};

// Lines borrow the original text, including any terminating newline.
// An empty optional asks the caller to display both texts in full.
std::optional<std::vector<DiffLine>> line_diff(std::string_view before, std::string_view after);

}  // namespace mitten
