#pragma once

#include <map>
#include <set>

#include "markdown_link.hpp"
#include "transcript_content.hpp"
#include "tui_markdown.hpp"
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
  bool empty() const { return content_.entries().empty(); }
  const acp_v1::TranscriptContent& content() const { return content_; }
  void scroll(int lines);
  void follow();
  bool following() const;
  bool searching() const { return search_.has_value(); }
  bool start_search(bool forward);
  void repeat_search(bool forward);
  void edit_search(std::string query);
  std::string_view search_query() const { return search_->query; }
  void finish_search(bool keep_position);
  std::string search_hint() const;
  int viewport_height() const { return height_; }
  void await_prompt() { preview_prompt_.reset(); }
  bool select_details();
  bool selecting_details() const { return selected_details_.has_value(); }
  void leave_details() { selected_details_.reset(); }
  void move_details(int direction);
  void toggle_selected_details();
  bool toggle_details_at(int x, int y);
  std::vector<acp_v1::ActivityId> tools() const { return content_.tools(); }
  const acp_v1::ToolCall* tool(const acp_v1::ActivityId& id) const { return content_.tool(id); }
  TranscriptLinks file_links() const;
  ftxui::Element render(int width, int height, bool working = false);

private:
  struct DetailsHeading {
    std::size_t entry;
    int row;
    int width;
  };

  struct Search {
    bool forward;
    int first_visible;
    int last_visible;
    std::string query;
    std::optional<RowMatch> match;
    bool edited = false;
    bool repeat = false;
  };

  std::optional<RowMatch> find_match(int row, std::size_t offset, bool forward, std::string_view query) const;
  void update_search(bool rows_changed);
  void toggle_details(std::size_t entry);
  void invalidate(std::size_t index);
  void render_message(const acp_v1::Message& message, int width, ftxui::Color background);
  void render_details(std::size_t index, int width);
  std::vector<Row> prompt_preview(int width, int height, int top) const;
  bool has_leading_separator(std::size_t index) const;
  std::size_t heading_row(std::size_t index) const;

  acp_v1::TranscriptContent content_;
  std::optional<std::size_t> preview_prompt_;
  std::vector<Row> rows_;
  std::vector<std::size_t> row_offsets_;
  std::optional<std::size_t> pending_append_;
  std::map<std::size_t, ReplyLayout> replies_;
  std::set<std::size_t> expanded_;
  std::vector<DetailsHeading> visible_details_;
  std::optional<std::size_t> selected_details_;
  std::optional<DetailsHeading> scroll_anchor_;
  std::optional<Search> search_;
  ftxui::Box box_{};
  std::optional<int> top_;
  std::size_t viewport_entry_ = 0;
  int rendered_top_ = 0;
  int rendered_bottom_ = 0;
  int width_ = 0;
  int height_ = 0;
};

}  // namespace mitten::tui
