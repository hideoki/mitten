#include "tui_markdown.hpp"

#include <algorithm>
#include <ftxui/screen/string.hpp>
#include <utility>

namespace mitten::tui {
namespace {

using ftxui::string_width;

std::string_view trim(std::string_view line) {
  const auto start = line.find_first_not_of(" \t\r");
  if (start == line.npos) return {};
  return line.substr(start, line.find_last_not_of(" \t\r") - start + 1);
}

std::string_view read_line(std::string_view reply, std::size_t offset) {
  const auto end = reply.find('\n', offset);
  return reply.substr(offset, end == reply.npos ? reply.npos : end - offset);
}

std::size_t leading_run(std::string_view text, char marker) {
  const auto end = text.find_first_not_of(marker);
  return end == text.npos ? text.size() : end;
}

std::vector<std::string> table_cells(std::string_view line) {
  line = trim(line);
  if (line.empty()) return {};
  if (line.starts_with('|')) line.remove_prefix(1);
  std::vector<std::string> cells;
  std::string cell;
  bool has_pipe = false;
  for (std::size_t i = 0; i < line.size(); ++i) {
    if (line[i] == '\\' && i + 1 < line.size() && line[i + 1] == '|') {
      cell += line[++i];
    } else if (line[i] == '|') {
      has_pipe = true;
      cells.emplace_back(trim(cell));
      cell.clear();
    } else {
      cell += line[i];
    }
  }
  if (!cell.empty() || !line.ends_with('|')) cells.emplace_back(trim(cell));
  return has_pipe || cells.size() > 1 ? cells : std::vector<std::string>{};
}

bool table_rule(const std::vector<std::string>& cells, std::size_t expected) {
  return cells.size() == expected && std::ranges::all_of(cells, [](std::string_view cell) {
           if (cell.starts_with(':')) cell.remove_prefix(1);
           if (cell.ends_with(':')) cell.remove_suffix(1);
           return !cell.empty() && leading_run(cell, '-') == cell.size();
         });
}

std::size_t list_marker(std::string_view line) {
  if (line.size() >= 2 && std::string_view("-+*").contains(line[0]) && line[1] == ' ') return 1;
  const auto end = line.find_first_not_of("0123456789");
  if (end > 0 && end <= 9 && end + 1 < line.size() && (line[end] == '.' || line[end] == ')') && line[end + 1] == ' ') {
    return end + 1;
  }
  return 0;
}

}  // namespace

void ReplyLayout::render_table_row(std::vector<Row>& rows, const Table& table, const std::vector<std::string>& cells,
                                   int width, std::string_view prefix, bool heading) {
  const auto count = table.headings.size();
  if (table.widths.empty()) {
    if (heading) {
      std::string text = table.headings.front();
      for (std::size_t i = 1; i < count; ++i) text += " / " + table.headings[i];
      wrap(rows, text, width, ACCENT, true, prefix);
    } else {
      for (std::size_t i = 0; i < std::min(count, cells.size()); ++i) {
        if (!cells[i].empty())
          wrap(rows, table.headings[i] + ": " + cells[i], width, ftxui::Color::Default, false, prefix);
      }
      rows.push_back({});
    }
    return;
  }

  std::vector<std::vector<Row>> columns(count);
  std::size_t height = 1;
  for (std::size_t i = 0; i < std::min(cells.size(), count); ++i) {
    wrap(columns[i], cells[i], table.widths[i]);
    height = std::max(height, columns[i].size());
  }
  for (std::size_t y = 0; y < height; ++y) {
    std::string text(prefix);
    for (std::size_t x = 0; x < count; ++x) {
      if (x != 0) text += " │ ";
      const auto value = y < columns[x].size() ? std::string_view(columns[x][y].text) : std::string_view{};
      text += value;
      if (x + 1 < count) text.append(table.widths[x] - string_width(value), ' ');
    }
    rows.push_back({.text = std::move(text), .color = heading ? ACCENT : ftxui::Color::Default,
                    .bold = heading, .copy_text = false});
    prefix = "  ";
  }
}

void ReplyLayout::render_line(std::vector<Row>& rows, std::string_view reply, std::size_t offset, std::string_view line,
                              int width, State& state) {
  if (line.ends_with('\r')) line.remove_suffix(1);
  const auto prefix = offset == 0 ? "* " : width >= 4 ? "  " : "";
  const auto indent = leading_run(line, ' ');
  const auto block = line.substr(indent);
  const char fence_char = !block.empty() && (block.front() == '`' || block.front() == '~') ? block.front() : '\0';
  const auto fence_length = indent <= 3 && fence_char != '\0' ? leading_run(block, fence_char) : 0;

  if (state.fence) {
    if (fence_char == state.fence->marker && fence_length >= state.fence->length &&
        trim(block.substr(fence_length)).empty()) {
      state.fence.reset();
    } else {
      wrap(rows, line, width, ftxui::Color::Default, false, width >= 8 ? "  │ " : prefix);
    }
    return;
  }

  if (state.table && offset == state.table->rule_offset) return;
  auto cells = line.contains('|') ? table_cells(line) : std::vector<std::string>{};
  if (state.table && !cells.empty()) {
    render_table_row(rows, *state.table, cells, width, prefix, false);
    return;
  }
  state.table.reset();

  if (fence_length >= 3) {
    const auto info = trim(block.substr(fence_length));
    if (fence_char != '`' || !info.contains('`')) {
      state.fence = Fence{fence_char, fence_length};
      const auto first = rows.size();
      wrap(rows, info.empty() ? "Code" : info, width, ACCENT, true, prefix);
      for (auto i = first; i < rows.size(); ++i) rows[i].copy_text = false;
      return;
    }
  }

  const auto next = reply.find('\n', offset);
  if (cells.size() >= 2 && next != reply.npos && table_rule(table_cells(read_line(reply, next + 1)), cells.size())) {
    auto table = std::make_shared<Table>(Table{.headings = std::move(cells), .rule_offset = next + 1});
    const int count = static_cast<int>(table->headings.size());
    const int content_width = width - 2 - (count - 1) * 3;
    if (content_width / count >= 4) {
      table->widths.assign(count, content_width / count);
      for (int i = 0; i < content_width % count; ++i) ++table->widths[i];
    }
    state.table = table;
    render_table_row(rows, *table, table->headings, width, prefix, true);
    return;
  }

  const auto hashes = indent <= 3 ? leading_run(block, '#') : 0;
  if (hashes >= 1 && hashes <= 6 && hashes < block.size() && block[hashes] == ' ') {
    auto heading = trim(block.substr(hashes + 1));
    const auto closing = heading.find_last_not_of('#');
    if (closing != heading.npos && closing + 1 < heading.size() && heading[closing] == ' ') {
      heading = trim(heading.substr(0, closing));
    }
    wrap(rows, heading, width, hashes <= 2 ? ACCENT : ftxui::Color::Default, true, prefix);
    return;
  }
  if (const auto marker = list_marker(block); marker > 0) {
    const auto label = marker == 1 ? std::string("• ") : std::string(block.substr(0, marker + 1));
    const auto bullet =
        std::string(prefix) + std::string(std::min<std::size_t>(indent, std::max(0, width - 8)), ' ') + label;
    if (string_width(bullet) + 2 <= width) {
      wrap(rows, block.substr(marker + 1), width, ftxui::Color::Default, false, bullet);
      return;
    }
  }
  wrap(rows, line, width, ftxui::Color::Default, false, prefix);
}

std::optional<std::string_view> code_block_at(std::string_view reply, std::size_t offset) {
  std::optional<std::string_view> previous;
  std::optional<std::size_t> start;
  char marker = '\0';
  std::size_t size = 0;
  for (std::size_t at = 0; at < reply.size();) {
    auto line = read_line(reply, at);
    const auto next = std::min(at + line.size() + 1, reply.size());
    if (line.ends_with('\r')) line.remove_suffix(1);
    const auto indent = leading_run(line, ' ');
    const auto part = line.substr(indent);
    if (indent <= 3 && !part.empty() && (part.front() == '`' || part.front() == '~')) {
      const auto length = leading_run(part, part.front());
      const auto info = trim(part.substr(length));
      if (start && part.front() == marker && length >= size && info.empty()) {
        previous = reply.substr(*start, at - *start);
        if (offset <= at) return previous;
        start.reset();
      } else if (!start && length >= 3 && (part.front() != '`' || !info.contains('`'))) {
        start = next;
        marker = part.front();
        size = length;
      }
    }
    at = next;
  }
  return start ? std::optional{reply.substr(*start)} : previous;
}

void ReplyLayout::append(std::vector<Row>& rows, std::string_view reply, int width) {
  auto current = tail_.value_or(Checkpoint{0, rows.size(), {}});
  rows.resize(current.row);
  std::optional<Checkpoint> previous;
  while (true) {
    auto state = current.state;
    const auto line = read_line(reply, current.offset);
    render_line(rows, reply, current.offset, line, width, state);
    for (auto index = current.row; index < rows.size(); ++index) rows[index].source_offset = current.offset;

    const auto end = current.offset + line.size();
    if (end == reply.size()) {
      // A streamed table rule can change how the preceding line should render.
      tail_ = previous.value_or(std::move(current));
      return;
    }
    previous = std::move(current);
    current = {end + 1, rows.size(), std::move(state)};
  }
}

}  // namespace mitten::tui
