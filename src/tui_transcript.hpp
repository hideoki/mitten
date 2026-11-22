#pragma once

#include <map>
#include <set>

#include "acp_v1.hpp"
#include "markdown_link.hpp"
#include "tui_view.hpp"

namespace mitten::tui {

void describe_tool(std::vector<Row>& rows, const acp_v1::ToolCall& tool, int width);
std::string_view activity_label(acp_v1::ActivityKind kind);
std::string activity_status(const acp_v1::ToolCall& tool);

struct TranscriptLinks {
  std::vector<MarkdownFileLink> entries;
  std::size_t reply_start = 0;
  std::size_t reply_count = 0;
  int selected = 0;
};

class Transcript {
public:
  void add(acp_v1::Event event);
  bool empty() const { return entries_.empty(); }
  void scroll(int lines);
  void follow();
  bool following() const;
  bool toggle_visible_details();
  bool toggle_details_at(int x, int y);
  std::vector<acp_v1::ActivityId> tools() const;
  const acp_v1::ToolCall* tool(const acp_v1::ActivityId& id) const;
  TranscriptLinks file_links() const;
  ftxui::Element render(int width, int height);

private:
  struct PendingAppend {
    std::size_t entry;
    std::size_t offset;
  };

  struct DetailsHeading {
    std::size_t entry;
    int row;
    int width;
  };

  void toggle_details(DetailsHeading heading);
  void invalidate(std::size_t index);
  void append_message(std::size_t index, const std::string& suffix);
  void render_message(const acp_v1::Message& message, int width, std::string_view arrow, bool expanded);
  std::size_t heading_row(std::size_t index) const;

  std::vector<acp_v1::Event> entries_;
  std::map<acp_v1::ActivityId, std::size_t> tools_;
  std::map<std::string, std::size_t, std::less<>> compactions_;
  std::map<std::pair<acp_v1::Message::Role, std::string>, std::size_t> messages_;
  std::vector<Row> rows_;
  std::vector<std::size_t> row_offsets_;
  std::optional<PendingAppend> pending_append_;
  std::set<std::size_t> expanded_;
  std::vector<DetailsHeading> visible_details_;
  std::optional<DetailsHeading> scroll_anchor_;
  ftxui::Box box_{};
  std::optional<int> top_;
  int width_ = 0;
  int height_ = 0;
};

}  // namespace mitten::tui
