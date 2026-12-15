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
  // Information copies trim layout padding from row ends. A row that holds user text verbatim keeps its whitespace.
  bool verbatim = false;
};

struct RowMatch {
  int row;
  std::size_t offset;
  std::size_t length;
};

struct RowSuffix {
  int row;
  ftxui::Element element;
  bool prefix = false;
};

inline constexpr int FORM_BODY_INDENT = 4;

std::string display_text(std::string_view input, bool multiline = true);
std::string fit_head(std::string text, int width);
std::string fit_tail(std::string text, int width);
void append_form_control(std::vector<Row>& rows, std::vector<RowSuffix>& suffixes, int width, std::string label,
                         bool focused, StyleRole role = StyleRole::Plain, std::string_view choice_mark = {});
void append_form_field(std::vector<Row>& rows, std::vector<RowSuffix>& suffixes, int width, std::string label,
                       std::optional<std::string> value, bool focused, bool directory = false);
void wrap(std::vector<Row>& rows, std::string_view value, int width, StyleRole role = StyleRole::Plain,
          std::string_view prefix = {}, bool emphasized = false, std::span<const Row::StyledSpan> marks = {});
// Styled ranges for the supported links within value[begin, end), relative to begin.
std::vector<Row::StyledSpan> link_marks(std::string_view value, std::size_t begin, std::size_t end);
int last_page(std::size_t rows, int height);

// Tracks which rows of a scrollable review were actually shown. Coverage is a prefix watermark, so a jump past
// unrendered rows (several scroll events before one redraw) never counts as reviewed. Any change of the layout key
// (content width, terminal size, visible rows or row count) discards the coverage.
struct ReviewCoverage {
  int top = 0;
  int bottom = 0;
  bool reviewed = false;
  int reviewed_rows = 0;
  int content_width = 0;
  int terminal_width = 0;
  int terminal_height = 0;
  int visible_height = 0;
  int total_rows = 0;

  // Input guards compare the live terminal size, which differs from the content width when the view is framed.
  bool matches_terminal(int width, int height) const { return width == terminal_width && height == terminal_height; }
  void update(int content, int rows, int visible, int terminal_w, int terminal_h);
};
ftxui::Element render_rows(const std::vector<Row>& rows, int top, int height, int highlight_start = -1,
                           int highlight_end = -1, std::optional<RowMatch> match = std::nullopt,
                           std::span<const RowSuffix> suffixes = {});
ftxui::Element render_menu(const std::vector<Row>& rows, int height, int selected, int selection_height = 1,
                           std::span<const RowSuffix> suffixes = {});

}  // namespace mitten::tui
