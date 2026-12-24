#pragma once

#include <ftxui/component/mouse.hpp>
#include <map>
#include <set>

#include "markdown_link.hpp"
#include "transcript_content.hpp"
#include "tui_markdown.hpp"
#include "tui_view.hpp"

namespace mitten::tui {

struct TranscriptLinks {
  std::vector<MarkdownLink> entries;
  std::size_t reply_start = 0;
  std::size_t reply_count = 0;
  int selected = 0;
  // True when the current reply has no links but other messages do.
  bool prefers_all = false;
};

class Transcript {
public:
  explicit Transcript(TranscriptDetailLevel level = TranscriptDetailLevel::Collapsed) : detail_level_(level) {}

  void add(acp::Event event);
  bool empty() const { return content_.entries().empty(); }
  const acp::TranscriptContent& content() const { return content_; }
  void scroll(int lines);
  void follow();
  bool following() const;
  bool searching() const { return search_.has_value(); }
  bool start_search(bool forward);
  void repeat_search(bool forward);
  // Starts a search for an earlier query and moves past the match it last showed.
  bool resume_search(bool forward, std::string_view query);
  bool search_matched() const { return search_->match.has_value(); }
  void edit_search(std::string query);
  std::string_view search_query() const { return search_->query; }
  bool searching_forward() const { return search_->forward; }
  void finish_search(bool keep_position);
  std::string search_hint() const;
  int viewport_height() const { return height_; }
  std::size_t cached_row_count() const { return rows_.size(); }
  int rendered_top_row() const { return rendered_top_; }
  bool layout_pending() const { return pending_append_.has_value() || entry_rows_.size() < content_.entries().size(); }
  void await_prompt() { preview_prompt_.reset(); }
  TranscriptDetailLevel detail_level() const { return detail_level_; }
  void set_detail_level(TranscriptDetailLevel level);
  bool select_details();
  bool selecting_details() const { return selected_details_.has_value(); }
  void leave_details() { selected_details_.reset(); }
  void move_details(int direction);
  void toggle_selected_details();
  bool toggle_details_at(int x, int y);
  bool select_text(const ftxui::Mouse& mouse);
  bool has_text_selection() const;
  void clear_text_selection() { text_selection_.reset(); }
  std::optional<std::string> selected_text() const;
  std::optional<std::string_view> reply_text(bool code_only) const;
  std::vector<acp::ActivityId> tools() const { return content_.tools(); }
  const acp::ToolCall* tool(const acp::ActivityId& id) const { return content_.tool(id); }
  TranscriptLinks file_links() const;
  ftxui::Element render(int width, int height, bool working = false);

private:
  struct EntryRows {
    std::size_t start;
    std::size_t heading;
    int heading_height = 1;
  };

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
    std::optional<int> paged_top;
    bool follow_output = false;
    bool edited = false;
    bool repeat = false;
  };

  // Viewport and interaction helpers (tui_transcript.cpp).
  std::optional<RowMatch> find_match(int row, std::size_t offset, bool forward, std::string_view query) const;
  void update_search(bool rows_changed);
  std::vector<Row> prompt_preview(int width, int height, int top) const;
  std::optional<std::size_t> current_reply() const;

  // Layout and cache helpers (tui_transcript_layout.cpp).
  // Brings the cached rows up to date for the width and restores a remembered viewport. Returns whether rows
  // changed.
  bool update_layout(int width);
  const std::vector<std::size_t>& detail_headings() const;
  bool details_expanded(std::size_t entry) const;
  bool toggle_details(std::size_t entry);
  void invalidate(std::size_t index);
  void invalidate_compact_activity(std::size_t index);
  std::size_t compact_activity_start(std::size_t index) const;
  void start_entry(std::size_t index, StyleRole role = StyleRole::Plain);
  void render_entry(std::size_t index, int width);
  void render_compact_activity(std::size_t first, int width);
  void render_message(const acp::Message& message, int width);
  void render_details(std::size_t index, int width, bool expanded, bool nested = false);
  std::size_t entry_end(std::size_t index) const;

  struct SelectionPoint {
    int row;
    int column;
    auto operator<=>(const SelectionPoint&) const = default;
  };

  struct TextSelection {
    SelectionPoint start;
    SelectionPoint end;
    bool dragging = true;
  };

  acp::TranscriptContent content_;
  std::optional<std::size_t> preview_prompt_;
  std::vector<Row> rows_;
  std::vector<EntryRows> entry_rows_;
  std::optional<std::size_t> pending_append_;
  std::map<std::size_t, ReplyLayout> replies_;
  TranscriptDetailLevel detail_level_;
  std::set<std::size_t> detail_overrides_;
  std::vector<std::size_t> compact_headings_;
  std::optional<std::size_t> compact_thought_heading_;
  bool compact_thought_expanded_ = false;
  std::vector<DetailsHeading> visible_details_;
  std::optional<std::size_t> selected_details_;
  bool reveal_selected_details_ = true;
  std::optional<DetailsHeading> scroll_anchor_;
  std::optional<Search> search_;
  std::optional<RowMatch> last_match_;
  ftxui::Box box_{};
  std::optional<TextSelection> text_selection_;
  int preview_height_ = 0;
  std::optional<int> top_;
  std::size_t viewport_entry_ = 0;
  std::size_t viewport_offset_ = 0;
  bool restore_viewport_ = false;
  int rendered_top_ = 0;
  int rendered_bottom_ = 0;
  int width_ = 0;
  int height_ = 0;
};

}  // namespace mitten::tui
