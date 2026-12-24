#pragma once

#include <memory>

#include "tui_view.hpp"

namespace mitten::tui {

std::optional<std::string_view> code_block_at(std::string_view reply, std::size_t offset);

class ReplyLayout {
public:
  void append(std::vector<Row>& rows, std::string_view reply, int width);

private:
  struct Fence {
    char marker;
    std::size_t length;
  };

  struct Table {
    std::vector<std::string> headings;
    std::vector<int> widths;
    std::size_t rule_offset;
  };

  struct State {
    std::optional<Fence> fence;
    std::shared_ptr<const Table> table;
  };

  struct Checkpoint {
    std::size_t offset;
    std::size_t row;
    State state;
  };

  static void render_line(std::vector<Row>& rows, std::string_view reply, std::size_t offset, std::string_view line,
                          int width, State& state);
  static void render_table_row(std::vector<Row>& rows, const Table& table, const std::vector<std::string>& cells,
                               int width, std::string_view prefix, bool heading);

  std::optional<Checkpoint> tail_;
};

}  // namespace mitten::tui
