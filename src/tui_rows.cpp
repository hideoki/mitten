#include "tui_view.hpp"

#include <algorithm>
#include <ftxui/screen/string.hpp>
#include <ranges>
#include <utility>

namespace mitten::tui {

using namespace ftxui;

std::string display_text(std::string_view input, bool multiline) {
  std::string output;
  for (const unsigned char byte : input) {
    if (byte == '\n') {
      output += multiline ? '\n' : ' ';
    } else if (byte == '\t') {
      output += "    ";
    } else if (byte >= 32 && byte != 127) {
      output += static_cast<char>(byte);
    }
  }
  return output;
}

std::string fit_head(std::string text, int width) {
  if (width <= 0) return {};
  if (string_width(text) <= width) return text;
  std::string shortened;
  int remaining = width - 1;
  for (const auto& glyph : Utf8ToGlyphs(text)) {
    const int glyph_width = string_width(glyph);
    if (glyph_width > remaining) break;
    remaining -= glyph_width;
    shortened += glyph;
  }
  return shortened + "…";
}

std::string fit_tail(std::string text, int width) {
  if (width <= 0) {
    return {};
  }
  if (string_width(text) <= width) {
    return text;
  }

  const auto glyphs = Utf8ToGlyphs(text);
  auto first = glyphs.size();
  int remaining = width - 1;
  while (first > 0) {
    const int glyph_width = string_width(glyphs[first - 1]);
    if (glyph_width > remaining) {
      break;
    }
    remaining -= glyph_width;
    --first;
  }

  std::string shortened = "…";
  for (const auto& glyph : glyphs | std::views::drop(first)) {
    shortened += glyph;
  }
  return shortened;
}

namespace {

int wrap_indent(int width, int prefix_width) { return width >= prefix_width + 2 ? prefix_width : 0; }

void wrap_text(std::vector<Row>& rows, std::string_view clean, int width, Color color, bool bold,
               std::string_view prefix, int indent_width) {
  const std::string indent(indent_width, ' ');
  std::string line(prefix);
  int columns = string_width(prefix);
  for (const auto part : std::views::split(clean, '\n')) {
    const auto line_text = std::string_view(part);
    for (const auto& glyph : Utf8ToGlyphs(line_text)) {
      const int glyph_width = string_width(glyph);
      if (columns > indent_width && columns + glyph_width > width) {
        rows.push_back({std::exchange(line, indent), color, bold});
        columns = indent_width;
      }
      line += glyph;
      columns += glyph_width;
    }
    rows.push_back({std::exchange(line, indent), color, bold});
    columns = indent_width;
  }
}

}  // namespace

void wrap(std::vector<Row>& rows, std::string_view value, int width, Color color, bool bold, std::string_view prefix) {
  wrap_text(rows, display_text(value), width, color, bold, prefix, wrap_indent(width, string_width(prefix)));
}

bool append_wrapped(std::vector<Row>& rows, std::size_t start, std::string_view suffix, int width,
                    std::string_view prefix) {
  const auto clean = display_text(suffix);
  if (clean.empty()) return true;
  // A split UTF-8 code point can require bytes that the first render discarded.
  if (is_utf8_continuation(clean.front())) return false;

  const int indent = wrap_indent(width, string_width(prefix));
  const std::string padding(indent, ' ');
  const auto line_prefix = rows.size() == start + 1 ? prefix : std::string_view(padding);
  auto last = std::move(rows.back());
  rows.pop_back();
  last.text.erase(0, line_prefix.size());
  last.text += clean;
  wrap_text(rows, last.text, width, last.color, last.bold, line_prefix, indent);
  return true;
}

int last_page(std::size_t rows, int height) { return std::max(0, static_cast<int>(rows) - height); }

Element render_rows(const std::vector<Row>& rows, int top, int height, int highlight_start, int highlight_end,
                    std::optional<RowMatch> match) {
  Elements lines;
  for (int index = top; index < static_cast<int>(rows.size()) && index < top + height; ++index) {
    const auto& row = rows[index];
    const bool highlighted = index >= highlight_start && index < highlight_end;
    const auto row_text = [&](std::size_t begin, std::size_t end, Color foreground, bool strong = false) {
      const auto segment = [&](std::size_t first, std::size_t last, bool matching = false) {
        auto element = text(row.text.substr(first, last - first)) | color(foreground);
        if (row.bold || strong) element |= bold;
        if (matching || (highlighted && !strong)) element |= inverted;
        return element;
      };
      if (!match || match->row != index || match->offset >= end || match->offset + match->length <= begin) {
        return segment(begin, end);
      }
      const auto first = std::max(begin, match->offset);
      const auto last = std::min(end, match->offset + match->length);
      return hbox({segment(begin, first), segment(first, last, true), segment(last, end)});
    };
    const auto add_line = [&](Element element) {
      if (row.background != Color::Default) element = element | bgcolor(row.background);
      lines.push_back(std::move(element));
    };
    const auto [offset, length] = row.action_label;
    if (length == 0 && !row.status_offset) {
      add_line(row_text(0, row.text.size(), row.color));
      continue;
    }
    Elements parts;
    if (length > 0) {
      parts.push_back(row_text(0, offset, row.color));
      parts.push_back(row_text(offset, offset + length, Color::White, true));
    }
    const auto title_offset = offset + length;
    const auto status_offset = row.status_offset.value_or(row.text.size());
    parts.push_back(row_text(title_offset, status_offset, row.color));
    if (row.status_offset) {
      parts.push_back(row_text(status_offset, row.text.size(), ACCENT));
    }
    add_line(hbox(std::move(parts)));
  }
  if (top + height >= static_cast<int>(rows.size())) {
    lines.push_back(filler());
  }
  return vbox(std::move(lines)) | size(HEIGHT, EQUAL, height);
}

Element render_menu(const std::vector<Row>& rows, int height, int selected, int selection_height) {
  const int top = std::clamp(selected + selection_height - height, 0, last_page(rows.size(), height));
  return render_rows(rows, top, height, selected, selected < 0 ? -1 : selected + selection_height);
}

}  // namespace mitten::tui
