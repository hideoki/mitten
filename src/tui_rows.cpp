#include <algorithm>
#include <format>
#include <ftxui/screen/string.hpp>
#include <ranges>
#include <utility>

#include "tui_glyphs.hpp"
#include "tui_view.hpp"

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
  int remaining = width - string_width(glyph::TRUNCATION);
  if (remaining < 0) return {};
  for (const auto& glyph : Utf8ToGlyphs(text)) {
    const int glyph_width = string_width(glyph);
    if (glyph_width > remaining) break;
    remaining -= glyph_width;
    shortened += glyph;
  }
  shortened += glyph::TRUNCATION;
  return shortened;
}

std::string fit_tail(std::string text, int width) {
  if (width <= 0) {
    return {};
  }
  if (string_width(text) <= width) {
    return text;
  }

  int remaining = width - string_width(glyph::TRUNCATION);
  if (remaining < 0) return {};
  const auto glyphs = Utf8ToGlyphs(text);
  auto first = glyphs.size();
  while (first > 0) {
    const int glyph_width = string_width(glyphs[first - 1]);
    if (glyph_width > remaining) {
      break;
    }
    remaining -= glyph_width;
    --first;
  }

  std::string shortened(glyph::TRUNCATION);
  for (const auto& glyph : glyphs | std::views::drop(first)) {
    shortened += glyph;
  }
  return shortened;
}

namespace {

void append_form_line(std::vector<Row>& rows, std::vector<RowSuffix>& suffixes, std::string prefix, std::string content,
                      bool focused, StyleRole role) {
  if (focused) {
    if (content.empty()) content = " ";
    auto target = text(std::move(content)) | style(role) | style(StyleRole::Selection);
    suffixes.push_back({static_cast<int>(rows.size()), hbox({std::move(target), filler()})});
    rows.push_back({std::move(prefix)});
  } else {
    rows.push_back({prefix + content, role});
  }
}

}  // namespace

void append_form_control(std::vector<Row>& rows, std::vector<RowSuffix>& suffixes, int width, std::string label,
                         bool focused, StyleRole role, std::string_view choice_mark) {
  auto prefix = std::format("{} ", focused ? glyph::FORM_FOCUS_MARKER : " ");
  if (!choice_mark.empty()) prefix = std::format("  {}{} ", prefix, choice_mark);
  label = fit_head(std::move(label), width - string_width(prefix));
  append_form_line(rows, suffixes, std::move(prefix), std::move(label), focused, role);
}

void append_form_field(std::vector<Row>& rows, std::vector<RowSuffix>& suffixes, int width, std::string label,
                       std::optional<std::string> value, bool focused, bool directory) {
  const auto prefix = std::format("{} ", focused ? glyph::FORM_FOCUS_MARKER : " ");
  rows.push_back({prefix + fit_head(std::move(label), width - string_width(prefix))});
  auto preview = value ? display_text(*value, false) : std::string(glyph::UNANSWERED_FIELD);
  const auto fit = directory ? fit_tail : fit_head;
  append_form_line(rows, suffixes, std::string(FORM_BODY_INDENT, ' '),
                   fit(std::move(preview), width - FORM_BODY_INDENT), focused,
                   value ? StyleRole::Plain : StyleRole::Secondary);
}

namespace {

int wrap_indent(int width, int prefix_width) { return width >= prefix_width + 2 ? prefix_width : 0; }

void wrap_text(std::vector<Row>& rows, std::string_view clean, int width, StyleRole role, bool emphasized,
               std::string_view prefix, int indent_width, std::span<const Row::StyledSpan> marks) {
  const std::string indent(indent_width, ' ');
  std::string line(prefix);
  int columns = string_width(prefix);
  std::size_t decoration = prefix.size();
  std::vector<Row::StyledSpan> spans;
  std::size_t position = 0;
  const auto push_row = [&](bool continuation) {
    rows.push_back({.text = std::exchange(line, indent),
                    .role = role,
                    .emphasized = emphasized,
                    .spans = std::exchange(spans, {}),
                    .copy_prefix = decoration,
                    .continuation = continuation});
    columns = indent_width;
    decoration = indent.size();
  };
  for (const auto part : std::views::split(clean, '\n')) {
    bool continuation = false;
    const auto line_text = std::string_view(part);
    for (const auto& glyph : Utf8ToGlyphs(line_text)) {
      const int glyph_width = string_width(glyph);
      if (columns > indent_width && columns + glyph_width > width) {
        push_row(continuation);
        continuation = true;
      }
      for (const auto& mark : marks) {
        if (position < mark.offset || position >= mark.offset + mark.length) continue;
        if (!spans.empty() && spans.back().role == mark.role && spans.back().offset + spans.back().length == line.size()) {
          spans.back().length += glyph.size();
        } else {
          spans.push_back({line.size(), glyph.size(), mark.role});
        }
        break;
      }
      line += glyph;
      position += glyph.size();
      columns += glyph_width;
    }
    push_row(continuation);
    ++position;
  }
}

}  // namespace

void wrap(std::vector<Row>& rows, std::string_view value, int width, StyleRole role, std::string_view prefix,
          bool emphasized, std::span<const Row::StyledSpan> marks) {
  std::vector<Row::StyledSpan> clean_marks;
  for (const auto& [offset, length, mark_role] : marks) {
    const auto begin = display_text(value.substr(0, offset)).size();
    const auto end = begin + display_text(value.substr(offset, length)).size();
    clean_marks.push_back({begin, end - begin, mark_role});
  }
  wrap_text(rows, display_text(value), width, role, emphasized, prefix, wrap_indent(width, string_width(prefix)),
            clean_marks);
}

int last_page(std::size_t rows, int height) { return std::max(0, static_cast<int>(rows) - height); }

void ReviewCoverage::update(int content, int rows, int visible, int terminal_w, int terminal_h) {
  if (content != content_width || terminal_w != terminal_width || terminal_h != terminal_height ||
      visible != visible_height || rows != total_rows) {
    content_width = content;
    terminal_width = terminal_w;
    terminal_height = terminal_h;
    visible_height = visible;
    total_rows = rows;
    reviewed_rows = 0;
  }
  bottom = last_page(rows, visible);
  top = std::clamp(top, 0, bottom);
  if (top <= reviewed_rows) reviewed_rows = std::max(reviewed_rows, top + visible);
  reviewed = reviewed_rows >= rows;
}

Element render_rows(const std::vector<Row>& rows, int top, int height, int highlight_start, int highlight_end,
                    std::optional<RowMatch> match, std::span<const RowSuffix> suffixes) {
  Elements lines;
  // The caller supplies suffixes in row order, including offscreen rows.
  auto suffix = std::ranges::lower_bound(suffixes, top, {}, &RowSuffix::row);
  for (int index = top; index < static_cast<int>(rows.size()) && index < top + height; ++index) {
    const auto& row = rows[index];
    const bool highlighted = index >= highlight_start && index < highlight_end;
    const auto row_text = [&](std::size_t begin, std::size_t end, StyleRole role, bool emphasized = false) {
      const auto segment = [&](std::size_t first, std::size_t last, bool matching = false) {
        auto element = text(row.text.substr(first, last - first));
        if (matching) return element | style(StyleRole::SearchMatch);
        if (highlighted && role != StyleRole::ToolAction) return element | style(StyleRole::Selection);
        return element;
      };
      const auto appearance = style(role, emphasized);
      if (!match || match->row != index || match->offset >= end || match->offset + match->length <= begin) {
        return segment(begin, end) | appearance;
      }
      const auto first = std::max(begin, match->offset);
      const auto last = std::min(end, match->offset + match->length);
      return hbox({segment(begin, first), segment(first, last, true), segment(last, end)}) | appearance;
    };
    const auto add_line = [&](Element element) {
      if (suffix != suffixes.end() && suffix->row == index) {
        element =
            suffix->prefix ? hbox({suffix->element, std::move(element)}) : hbox({std::move(element), suffix->element});
        ++suffix;
      }
      lines.push_back(std::move(element));
    };
    if (row.spans.empty()) {
      add_line(row_text(0, row.text.size(), row.role, row.emphasized));
      continue;
    }
    Elements parts;
    std::size_t start = 0;
    for (const auto& [offset, length, role] : row.spans) {
      if (start < offset) parts.push_back(row_text(start, offset, row.role, row.emphasized));
      start = offset + length;
      parts.push_back(row_text(offset, start, role));
    }
    if (start < row.text.size()) parts.push_back(row_text(start, row.text.size(), row.role, row.emphasized));
    add_line(hbox(std::move(parts)));
  }
  if (top + height >= static_cast<int>(rows.size())) {
    lines.push_back(filler());
  }
  return vbox(std::move(lines)) | size(HEIGHT, EQUAL, height);
}

Element render_menu(const std::vector<Row>& rows, int height, int selected, int selection_height,
                    std::span<const RowSuffix> suffixes) {
  const int top = std::clamp(selected + selection_height - height, 0, last_page(rows.size(), height));
  return render_rows(rows, top, height, selected, selected < 0 ? -1 : selected + selection_height, std::nullopt,
                     suffixes);
}

}  // namespace mitten::tui
