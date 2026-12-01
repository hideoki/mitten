#pragma once

#include <cstddef>
#include <ftxui/dom/elements.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "tui_style.hpp"

namespace mitten::tui {

struct Row {
  struct StyledSpan {
    std::size_t offset;
    std::size_t length;
    StyleRole role;
  };

  std::string text;
  StyleRole role = StyleRole::Plain;
  bool emphasized = false;
  std::vector<StyledSpan> spans{};
  std::size_t source_offset = 0;
  std::size_t copy_prefix = 0;
  bool continuation = false;
  bool copy_text = true;
};

struct RowMatch {
  int row;
  std::size_t offset;
  std::size_t length;
};

struct RowSuffix {
  int row;
  ftxui::Element element;
};

std::string display_text(std::string_view input, bool multiline = true);
std::string fit_head(std::string text, int width);
std::string fit_tail(std::string text, int width);
void wrap(std::vector<Row>& rows, std::string_view value, int width, StyleRole role = StyleRole::Plain,
          std::string_view prefix = {}, bool emphasized = false, std::span<const Row::StyledSpan> marks = {});
// Styled ranges for the supported links within value[begin, end), relative to begin.
std::vector<Row::StyledSpan> link_marks(std::string_view value, std::size_t begin, std::size_t end);
int last_page(std::size_t rows, int height);
ftxui::Element render_rows(const std::vector<Row>& rows, int top, int height, int highlight_start = -1,
                           int highlight_end = -1, std::optional<RowMatch> match = std::nullopt,
                           std::span<const RowSuffix> suffixes = {});
ftxui::Element render_menu(const std::vector<Row>& rows, int height, int selected, int selection_height = 1,
                           std::span<const RowSuffix> suffixes = {});

}  // namespace mitten::tui
