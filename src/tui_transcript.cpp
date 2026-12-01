#include "tui_transcript.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <ftxui/screen/string.hpp>
#include <iterator>
#include <ranges>
#include <utility>

#include "tui_glyphs.hpp"
#include "tui_tool_details.hpp"

namespace mitten::tui {

using namespace ftxui;

using acp_v1::ActivityKind;
using acp_v1::Message;
using acp_v1::ToolCall;

namespace {

std::string interaction_outcome(const acp_v1::InteractionEntry& entry) {
  using enum acp_v1::InteractionResolved::Outcome;
  if (!entry.response) return "Pending";
  switch (entry.response->outcome) {
    case Answered:
      return "Answered";
    case Declined:
      return "Declined";
    case Cancelled:
      return "Cancelled";
    case Withdrawn:
      return "Withdrawn";
    case Interrupted:
      return "Interrupted";
    case OpenApproved:
      return "Open approved";
    case Selected: {
      const auto& option = *entry.response->option;
      if (option.kind == "allow_once") return "Allow once";
      if (option.kind == "allow_always") return "Allow always";
      if (option.kind == "reject_once") return "Reject once";
      if (option.kind == "reject_always") return "Reject always";
      return "Selected " + permission_label(option.name);
    }
  }
  std::unreachable();
}

std::string interaction_value(const acp_v1::FormValue& value) {
  return std::visit(
      [](const auto& item) -> std::string {
        using T = std::remove_cvref_t<decltype(item)>;
        if constexpr (std::same_as<T, std::string>) {
          return permission_value(item, true);
        } else if constexpr (std::same_as<T, std::vector<std::string>>) {
          std::string result = "[";
          for (const auto& choice : item) {
            if (result.size() > 1) result += ", ";
            result += permission_value(choice);
          }
          return result + "]";
        } else {
          return std::format("{}", item);
        }
      },
      value);
}

constexpr std::size_t INLINE_TOOL_LINES = 12;

bool search_equal(char a, char b) {
  const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; };
  return lower(a) == lower(b);
}

bool is_user_message(const acp_v1::TranscriptContent::Entry& entry) {
  const auto* message = std::get_if<Message>(&entry);
  return message && message->role == Message::Role::User;
}

bool is_compact_activity(const acp_v1::TranscriptContent::Entry& entry) {
  if (const auto* tool = std::get_if<ToolCall>(&entry)) {
    return tool->source == ActivityKind::Tool || tool->source == ActivityKind::Terminal;
  }
  return std::holds_alternative<acp_v1::ThoughtGroup>(entry);
}

ToolOutcome compact_tool_outcome(const acp_v1::TranscriptContent& content, std::size_t index, const ToolCall& tool,
                                 ToolOutcome outcome) {
  if (outcome != ToolOutcome::Succeeded || !tool.content) return outcome;
  for (const auto& item : *tool.content) {
    const auto terminal_id = item.terminal_reference();
    if (!terminal_id || content.terminal_owner(*terminal_id) != index) continue;
    const auto* terminal = content.tool({ActivityKind::Terminal, std::string(*terminal_id)});
    if (terminal && tool_heading_status(*terminal).outcome == ToolOutcome::Failed) return ToolOutcome::Failed;
  }
  return outcome;
}

std::optional<ActivityKind> command_counterpart(ActivityKind source) {
  if (source == ActivityKind::Tool) return ActivityKind::Terminal;
  if (source == ActivityKind::Terminal) return ActivityKind::Tool;
  return std::nullopt;
}

Row thought_heading(const acp_v1::ThoughtGroup& group, std::string_view arrow, int width, bool expanded) {
  if (width == string_width(arrow)) return {std::string(arrow), StyleRole::Thinking, true};
  std::string title = std::string(arrow) + " Thinking(" + std::to_string(group.messages.size()) + ")";
  if (!expanded && width - string_width(title) > 2) {
    const auto preview = display_text(group.messages.back().text, false);
    if (!preview.empty()) title += "  " + preview;
  }
  return {fit_head(std::move(title), width), StyleRole::Thinking, true};
}

}  // namespace

void Transcript::add(acp_v1::Event event) {
  const auto& entries = content_.entries();
  const auto previous_size = entries.size();
  const bool user_message =
      std::holds_alternative<Message>(event) && std::get<Message>(event).role == Message::Role::User;
  const bool output_chunk = std::holds_alternative<acp_v1::TerminalOutputChunk>(event) ||
                            std::holds_alternative<acp_v1::ToolContentChunk>(event);
  const auto [index, append, related_activity] = content_.add(std::move(event));
  if (index == entries.size()) return;
  const bool added = entries.size() != previous_size;
  if (detail_level_ == TranscriptDetailLevel::Compact) {
    if (added) {
      // The former tail can become the first entry of an activity group.
      compact_thought_expanded_ = false;
      if (selected_details_ && compact_thought_heading_ == selected_details_) leave_details();
      if (scroll_anchor_ && compact_thought_heading_ == scroll_anchor_->entry) scroll_anchor_.reset();
    }
    if (related_activity) invalidate_compact_activity(*related_activity);
    if (added && index > 0 && is_compact_activity(entries[index - 1]) &&
        (is_compact_activity(entries[index]) || std::holds_alternative<acp_v1::ThoughtGroup>(entries[index - 1]))) {
      invalidate_compact_activity(index - 1);
    } else if (!added && is_compact_activity(entries[index])) {
      if (!output_chunk || (!detail_overrides_.empty() && details_expanded(compact_activity_start(index)))) {
        invalidate_compact_activity(index);
      }
      return;
    }
  }
  if (added) {
    if (user_message) preview_prompt_ = index;
    if (detail_level_ != TranscriptDetailLevel::Compact) {
      if (const auto* tool = std::get_if<ToolCall>(&entries[index])) {
        if (const auto counterpart = command_counterpart(tool->source)) {
          if (const auto paired = content_.tool_index({*counterpart, tool->tool_call_id})) invalidate(*paired);
        }
      }
    }
    return;
  }
  if (append && *append == std::get<Message>(entries[index]).text.size()) return;
  if (append && pending_append_ == index) return;
  if (append && replies_.contains(index)) {
    if (pending_append_ && *pending_append_ < index) {
      invalidate(index);
      return;
    }
    invalidate(index + 1);
    pending_append_ = index;
    return;
  }
  invalidate(index);
}

void Transcript::scroll(int lines) {
  clear_text_selection();
  leave_details();
  scroll_anchor_.reset();
  restore_viewport_ = false;
  const int next = std::clamp(top_.value_or(rendered_bottom_) + lines, 0, rendered_bottom_);
  top_ = next < rendered_bottom_ ? std::optional{next} : std::nullopt;
}

void Transcript::follow() {
  clear_text_selection();
  leave_details();
  top_.reset();
  scroll_anchor_.reset();
  restore_viewport_ = false;
}
bool Transcript::following() const { return !top_; }

bool Transcript::start_search(bool forward) {
  if (empty()) return false;
  search_ = Search{.forward = forward, .first_visible = rendered_top_, .last_visible = rendered_top_ + height_ - 1};
  return true;
}

void Transcript::repeat_search(bool forward) {
  search_->forward = forward;
  search_->repeat = true;
}

void Transcript::edit_search(std::string query) {
  search_->query = std::move(query);
  search_->edited = true;
}

std::string Transcript::search_hint() const {
  const auto direction = search_->forward ? "Forward" : "Backward";
  const auto status = !search_->query.empty() && !search_->match ? " (no match)" : "";
  return std::string(direction) + " transcript search" + status + " · " + display_text(search_->query, false) +
         " · C-s/C-r repeat · Enter keep · Esc cancel";
}

void Transcript::finish_search(bool keep_position) {
  if (keep_position && search_->match) {
    top_ = rendered_top_;
    scroll_anchor_.reset();
    restore_viewport_ = false;
    leave_details();
  }
  search_.reset();
}

std::optional<RowMatch> Transcript::find_match(int row, std::size_t offset, bool forward, std::string_view query) const {
  if (!forward) row = std::min(row, static_cast<int>(rows_.size()) - 1);
  for (; row >= 0 && row < std::ssize(rows_); row += forward ? 1 : -1) {
    const std::string_view line = rows_[row].text;
    const auto pos = std::min(offset, line.size());
    const auto part = forward ? line.substr(pos) : line.substr(0, pos);
    const auto found = forward ? std::ranges::search(part, query, search_equal)
                               : std::ranges::find_end(part, query, search_equal);
    if (!found.empty()) return RowMatch{row, static_cast<std::size_t>(found.begin() - line.begin()), query.size()};
    offset = forward ? 0 : std::string_view::npos;
  }
  return std::nullopt;
}

void Transcript::update_search(bool rows_changed) {
  auto& search = *search_;
  const bool edited = std::exchange(search.edited, false);
  const bool repeat = std::exchange(search.repeat, false);
  if (search.query.empty()) {
    search.match.reset();
    return;
  }
  if (!edited && !repeat && !rows_changed) return;
  const auto current = search.match;
  if (current && !repeat && current->row < std::ssize(rows_)) {
    const std::string_view line = rows_[current->row].text;
    if (current->offset <= line.size() &&
        std::ranges::equal(line.substr(current->offset, search.query.size()), search.query, search_equal)) {
      search.match->length = search.query.size();
      return;
    }
  }
  const bool forward = search.forward;
  const int row = current ? current->row : forward ? search.first_visible : search.last_visible;
  const auto offset = current ? forward ? current->offset + repeat : current->offset + (repeat ? 0 : search.query.size())
                              : forward ? 0 : std::string_view::npos;
  search.match = find_match(row, offset, forward, search.query);
  if (!search.match) {
    search.match = find_match(forward ? 0 : static_cast<int>(rows_.size()) - 1,
                             forward ? 0 : std::string_view::npos, forward, search.query);
  }
}

void Transcript::set_detail_level(TranscriptDetailLevel level) {
  if (level != detail_level_ || !detail_overrides_.empty() || compact_thought_expanded_) {
    restore_viewport_ = !following();
    invalidate(0);
    compact_headings_.clear();
    compact_thought_heading_.reset();
    visible_details_.clear();
  }
  detail_level_ = level;
  detail_overrides_.clear();
  compact_thought_expanded_ = false;
  leave_details();
  scroll_anchor_.reset();
}

bool Transcript::details_expanded(std::size_t entry) const {
  if (compact_thought_heading_ == entry) return compact_thought_expanded_;
  if (const auto* interaction = std::get_if<acp_v1::InteractionEntry>(&content_.entries()[entry]);
      interaction && !interaction->response)
    return detail_overrides_.contains(entry);
  return (detail_level_ == TranscriptDetailLevel::Expanded) != detail_overrides_.contains(entry);
}

const std::vector<std::size_t>& Transcript::detail_headings() const {
  return detail_level_ == TranscriptDetailLevel::Compact ? compact_headings_ : content_.detail_entries();
}

bool Transcript::select_details() {
  const auto& headings = detail_headings();
  if (headings.empty()) return false;
  if (selected_details_) return true;
  if (visible_details_.empty()) {
    const auto next = std::ranges::upper_bound(headings, viewport_entry_);
    selected_details_ = next == headings.begin() ? *next : *std::prev(next);
  } else {
    selected_details_ = visible_details_.back().entry;
  }
  top_ = rendered_top_;
  return true;
}

void Transcript::move_details(int direction) {
  if (!selected_details_) return;
  const auto& headings = detail_headings();
  if (headings.empty()) return;
  const auto current = std::ranges::lower_bound(headings, *selected_details_);
  const auto offset = std::clamp(current - headings.begin() + direction, std::ptrdiff_t{0}, std::ssize(headings) - 1);
  const auto target = headings[offset];
  if (target == *selected_details_) return;
  selected_details_ = target;
  if (!std::ranges::contains(visible_details_, target, &DetailsHeading::entry)) scroll_anchor_.reset();
}

void Transcript::toggle_selected_details() {
  if (selected_details_) toggle_details(*selected_details_);
}

bool Transcript::toggle_details_at(int x, int y) {
  if (!box_.Contain(x, y)) return false;
  const auto heading = std::ranges::find(visible_details_, y - box_.y_min, &DetailsHeading::row);
  if (heading == visible_details_.end() || x - box_.x_min >= heading->width) return false;
  if (!toggle_details(heading->entry)) return false;
  if (selected_details_) selected_details_ = heading->entry;
  return true;
}

bool Transcript::toggle_details(std::size_t entry) {
  const bool compact = detail_level_ == TranscriptDetailLevel::Compact;
  if (compact_thought_heading_ == entry) {
    if (entry + 1 != content_.entries().size()) return false;
    compact_thought_expanded_ = !compact_thought_expanded_;
  } else if (detail_overrides_.erase(entry) == 0) {
    detail_overrides_.insert(entry);
  }
  const auto heading = std::ranges::find(visible_details_, entry, &DetailsHeading::entry);
  scroll_anchor_ = heading != visible_details_.end() ? *heading : DetailsHeading{entry, height_ - 1, 0};
  invalidate(compact ? compact_activity_start(entry) : entry);
  return true;
}

bool Transcript::select_text(const Mouse& mouse) {
  const auto point = SelectionPoint{std::clamp(mouse.y - box_.y_min - preview_height_, 0, std::max(0, height_ - 1)),
                                    std::max(0, mouse.x - box_.x_min)};
  if (mouse.motion == Mouse::Pressed) {
    clear_text_selection();
    if (box_.Contain(mouse.x, mouse.y) && mouse.y >= box_.y_min + preview_height_) {
      text_selection_ = TextSelection{point, point};
    }
  } else if (text_selection_ && text_selection_->dragging) {
    text_selection_->end = point;
    if (mouse.motion == Mouse::Released) {
      if (text_selection_->start == point) {
        clear_text_selection();
        toggle_details_at(mouse.x, mouse.y);
        return true;
      }
      text_selection_->dragging = false;
    }
  }
  return false;
}

bool Transcript::has_text_selection() const {
  return text_selection_ && text_selection_->start != text_selection_->end;
}

std::optional<std::string> Transcript::selected_text() const {
  if (!has_text_selection()) return {};
  const auto [first, last] = std::minmax(text_selection_->start, text_selection_->end);
  std::string result;
  bool have_row = false;
  for (int y = first.row; y <= last.row && rendered_top_ + y < std::ssize(rows_); ++y) {
    const auto& row = rows_[rendered_top_ + y];
    if (!row.copy_text) continue;
    const auto begin = y == first.row ? first.column : 0;
    const auto end = y == last.row ? last.column + 1 : width_;
    int column = string_width(row.text.substr(0, row.copy_prefix));
    if (have_row && !row.continuation) result += '\n';
    // The range is measured in terminal columns. Keep a wide glyph intact at a boundary.
    for (const auto& glyph : Utf8ToGlyphs(row.text.substr(row.copy_prefix))) {
      const auto next = column + string_width(glyph);
      if (column < end && next > begin) result += glyph;
      column = next;
    }
    have_row = true;
  }
  if (result.empty()) return {};
  return result;
}

std::optional<std::size_t> Transcript::current_reply() const {
  const auto is_reply = [](const auto& event) {
    const auto* message = std::get_if<Message>(&event);
    return message && message->role == Message::Role::Agent;
  };
  const auto top = static_cast<std::size_t>(rendered_top_);
  const auto viewport_end = top + height_;
  auto end = rows_.size();
  for (auto index = entry_rows_.size(); index > 0 && end > top; --index) {
    const auto start = entry_rows_[index - 1].heading;
    if (start < viewport_end && is_reply(content_.entries()[index - 1])) {
      return index - 1;
    }
    end = entry_rows_[index - 1].start;
  }
  const auto latest = std::find_if(content_.entries().rbegin(), content_.entries().rend(), is_reply);
  if (latest == content_.entries().rend()) return {};
  return static_cast<std::size_t>(latest.base() - content_.entries().begin() - 1);
}

std::optional<std::string_view> Transcript::reply_text(bool code_only) const {
  const auto index = current_reply();
  if (!index) return {};
  const std::string_view reply = std::get<Message>(content_.entries()[*index]).text;
  if (!code_only) return reply;
  std::size_t offset = 0;
  const auto top = static_cast<std::size_t>(rendered_top_);
  if (*index < entry_rows_.size()) {
    if (top >= entry_end(*index)) offset = reply.size();
    else if (top > entry_rows_[*index].heading) offset = rows_[top].source_offset;
  }
  return code_block_at(reply, offset);
}

TranscriptLinks Transcript::file_links() const {
  TranscriptLinks result;
  const auto reply = current_reply();
  const auto top = static_cast<std::size_t>(rendered_top_);

  for (std::size_t index = 0; index < content_.entries().size(); ++index) {
    const auto* message = std::get_if<Message>(&content_.entries()[index]);
    if (!message || (message->role != Message::Role::Agent && message->role != Message::Role::User)) continue;
    auto links = markdown_links(message->text);
    if (index == reply) {
      result.reply_start = result.entries.size();
      result.reply_count = links.size();
      if (!links.empty() && index < entry_rows_.size()) {
        const auto start = entry_rows_[index].heading;
        const auto end = entry_end(index);
        if (top >= end) {
          result.selected = static_cast<int>(links.size() - 1);
        } else if (top > start) {
          const auto visible = std::ranges::lower_bound(links, rows_[top].source_offset, {}, &MarkdownLink::offset);
          result.selected = static_cast<int>(std::min(visible, links.end() - 1) - links.begin());
        }
      }
    }
    result.entries.insert(result.entries.end(), std::make_move_iterator(links.begin()),
                          std::make_move_iterator(links.end()));
  }
  if (result.reply_count == 0 && !result.entries.empty()) {
    result.prefers_all = true;
    // Start at the nearest link before the current reply, or the latest link when there is no current reply.
    result.selected = static_cast<int>(reply ? std::max<std::size_t>(result.reply_start, 1) - 1 : result.entries.size() - 1);
  }
  return result;
}

std::vector<Row> Transcript::prompt_preview(int width, int height, int top) const {
  if (!preview_prompt_ || height < 2) return {};
  const auto index = *preview_prompt_;
  const auto first = entry_rows_[index].heading;
  // The last row of a user message is its blank separator.
  const auto end = entry_end(index) - 1;
  if (first == end || end > static_cast<std::size_t>(top)) return {};

  const auto limit = static_cast<std::size_t>(std::min(2, height - 1));
  const auto last = std::min(first + limit, end);
  std::vector<Row> preview(rows_.begin() + first, rows_.begin() + last);
  if (last < end) preview.back().text += glyph::PROMPT_PREVIEW_OMISSION;
  for (auto& row : preview) {
    row.text = fit_head(std::move(row.text), width);
    row.role = StyleRole::PromptPreview;
  }
  return preview;
}

Element Transcript::render(int width, int height, bool working) {
  if (width != width_ || height != height_ + preview_height_) clear_text_selection();
  if (width != width_) {
    width_ = width;
    invalidate(0);
  }
  const auto append = std::exchange(pending_append_, std::nullopt);
  if (append) {
    const auto& message = std::get<Message>(content_.entries()[*append]);
    replies_.at(*append).append(rows_, message.text, width);
  }
  const auto& entries = content_.entries();
  const bool rows_changed = append.has_value() || entry_rows_.size() < entries.size();
  const bool compact = detail_level_ == TranscriptDetailLevel::Compact;
  compact_headings_.erase(std::ranges::lower_bound(compact_headings_, entry_rows_.size()), compact_headings_.end());
  if (compact_thought_heading_ && *compact_thought_heading_ >= entry_rows_.size()) compact_thought_heading_.reset();
  while (entry_rows_.size() < entries.size()) {
    const auto index = entry_rows_.size();
    if (compact && is_compact_activity(entries[index])) {
      render_compact_activity(index, width);
    } else {
      render_entry(index, width);
    }
  }
  const auto& headings = detail_headings();
  if (compact && rows_changed) {
    if (selected_details_ && !std::ranges::binary_search(headings, *selected_details_)) leave_details();
    if (scroll_anchor_ && !std::ranges::binary_search(headings, scroll_anchor_->entry)) scroll_anchor_.reset();
  }

  if (std::exchange(restore_viewport_, false) && viewport_entry_ < entry_rows_.size()) {
    auto index = viewport_entry_;
    if (compact && entry_rows_[index].start == entry_end(index) && is_compact_activity(entries[index])) {
      index = compact_activity_start(index);
    }
    const auto first = entry_rows_[index].start;
    const auto end = std::max(first + 1, entry_end(index));
    top_ = static_cast<int>(first + std::min(viewport_offset_, end - first - 1));
  }
  if (search_) update_search(rows_changed);
  const auto match = search_ ? search_->match : std::nullopt;
  const int highlighted =
      !search_ && selected_details_ ? static_cast<int>(entry_rows_[*selected_details_].heading) : -1;
  const bool ends_with_user = !entries.empty() && is_user_message(entries.back());
  const auto bottom_for = [&](int body_height) {
    return last_page(rows_.size() - (body_height == 1 && ends_with_user), body_height);
  };
  const auto view_top = [&](int preview_height) {
    const int body_height = height - preview_height;
    const int bottom = bottom_for(body_height);
    int top = std::min(top_.value_or(bottom), bottom);
    if (scroll_anchor_) {
      const auto [entry, row, _] = *scroll_anchor_;
      const auto& layout = entry_rows_[entry];
      const int last_heading_row = body_height - layout.heading_height - details_expanded(entry);
      const int anchor_row = std::clamp(row - preview_height, 0, std::max(0, last_heading_row));
      // Allow empty space below the end so collapsing a section can keep its heading in place.
      top = std::max(0, static_cast<int>(layout.heading) - anchor_row);
    }
    if (match) top = std::clamp(top, std::max(0, match->row - body_height + 1), match->row);
    if (highlighted >= 0) top = std::clamp(top, std::max(0, highlighted - body_height + 1), highlighted);
    return top;
  };

  // Decide whether to pin the prompt before reserving space for its preview.
  const int unpinned_top = view_top(0);
  const auto preview = working ? prompt_preview(width, height, unpinned_top) : std::vector<Row>{};
  const int preview_height = static_cast<int>(preview.size());
  if (preview_height != preview_height_) clear_text_selection();
  preview_height_ = preview_height;
  height_ = height - preview_height;
  rendered_bottom_ = bottom_for(height_);
  const int top = preview_height ? view_top(preview_height) : unpinned_top;
  if (top != rendered_top_) clear_text_selection();
  if (!search_) {
    top_ = selected_details_ || scroll_anchor_ || top != rendered_bottom_
               ? std::optional{top}
               : std::nullopt;
  }
  rendered_top_ = top;

  visible_details_.clear();
  const auto after_top = std::ranges::upper_bound(entry_rows_, static_cast<std::size_t>(top), {}, &EntryRows::start);
  const auto first = after_top == entry_rows_.begin() ? after_top : std::prev(after_top);
  const auto viewport_entry = static_cast<std::size_t>(first - entry_rows_.begin());
  if (!search_) {
    viewport_entry_ = viewport_entry;
    viewport_offset_ = first != entry_rows_.end() ? top - first->start : 0;
  }
  auto entry = std::ranges::lower_bound(headings, viewport_entry);
  for (; entry != headings.end(); ++entry) {
    const auto heading = entry_rows_[*entry].heading;
    const int row = static_cast<int>(heading) - top;
    if (row >= height_) break;
    if (row >= 0) visible_details_.push_back({*entry, row + preview_height, string_width(rows_[heading].text)});
  }
  auto body = render_rows(rows_, top, height_, highlighted, highlighted + 1, match);
  if (preview_height) {
    return vbox({render_rows(preview, 0, preview_height) | selectionStyleReset, std::move(body)}) | reflect(box_);
  }
  return body | reflect(box_);
}

void Transcript::start_entry(std::size_t index, StyleRole role) {
  auto previous = index;
  if (detail_level_ == TranscriptDetailLevel::Compact) {
    const auto hidden = std::ranges::lower_bound(entry_rows_, rows_.size(), {}, &EntryRows::start);
    previous = static_cast<std::size_t>(hidden - entry_rows_.begin());
  }
  // A user message supplies the separator for the entry that follows it.
  const auto& entries = content_.entries();
  const bool separator = previous == 0 ? is_user_message(entries[index]) : !is_user_message(entries[previous - 1]);
  entry_rows_.push_back({rows_.size(), rows_.size() + separator});
  if (separator) rows_.push_back({.text = {}, .role = role});
}

std::size_t Transcript::entry_end(std::size_t index) const {
  return index + 1 < entry_rows_.size() ? entry_rows_[index + 1].start : rows_.size();
}

std::size_t Transcript::compact_activity_start(std::size_t index) const {
  const auto& entries = content_.entries();
  while (index > 0 && is_compact_activity(entries[index - 1])) --index;
  return index;
}

void Transcript::invalidate_compact_activity(std::size_t index) {
  if (index >= entry_rows_.size()) return;
  restore_viewport_ = !following();
  invalidate(compact_activity_start(index));
}

void Transcript::invalidate(std::size_t index) {
  if (pending_append_ && *pending_append_ >= index) pending_append_.reset();
  replies_.erase(replies_.lower_bound(index), replies_.end());
  if (index < entry_rows_.size()) {
    rows_.resize(entry_rows_[index].start);
    entry_rows_.resize(index);
  }
}

void Transcript::render_entry(std::size_t index, int width) {
  const auto& entry = content_.entries()[index];
  start_entry(index, is_user_message(entry) ? StyleRole::UserMessage : StyleRole::Plain);
  if (const auto* message = std::get_if<Message>(&entry)) {
    if (message->role == Message::Role::Agent) {
      replies_[index].append(rows_, message->text, width);
    } else {
      render_message(*message, width);
    }
  } else if (const auto* notice = std::get_if<acp_v1::Notice>(&entry)) {
    const bool error = notice->severity == "error";
    const bool warning = notice->severity == "warning";
    const auto label = error ? "Error" : warning ? "Warning" : "Notice";
    const auto role = error ? StyleRole::Error : warning ? StyleRole::Warning : StyleRole::Heading;
    wrap(rows_, std::format("{} {} {}", label, glyph::DETAIL_SEPARATOR, notice->title), width, role, {}, true);
    if (notice->description) wrap(rows_, *notice->description, width);
  } else {
    render_details(index, width, details_expanded(index));
  }
}

void Transcript::render_compact_activity(std::size_t first, int width) {
  struct Summary {
    ToolOutcome outcome;
    std::string_view label;
    StyleRole role;
    std::vector<std::pair<std::string_view, std::size_t>> counts{};
  };
  std::array summaries{
      Summary{ToolOutcome::Succeeded, "Succeeded", StyleRole::ActivitySucceeded},
      Summary{ToolOutcome::Failed, "Failed", StyleRole::Error},
      Summary{ToolOutcome::Cancelled, "Cancelled", StyleRole::Secondary},
      Summary{ToolOutcome::Finished, "Finished", StyleRole::Secondary},
  };
  const auto& entries = content_.entries();
  const bool expanded = detail_overrides_.contains(first);
  auto end = first;
  bool has_summary = false;
  std::vector<std::pair<std::size_t, HeadingStatus>> active;
  for (; end < entries.size() && is_compact_activity(entries[end]); ++end) {
    const auto* tool = std::get_if<ToolCall>(&entries[end]);
    if (!tool) continue;
    auto status = tool_heading_status(*tool);
    if (status.outcome == ToolOutcome::Active) {
      if (!expanded) active.emplace_back(end, std::move(status));
    } else if (tool->source != ActivityKind::Terminal || !content_.terminal_owner(tool->tool_call_id)) {
      has_summary = true;
      const auto outcome = compact_tool_outcome(content_, end, *tool, status.outcome);
      auto& counts = std::ranges::find(summaries, outcome, &Summary::outcome)->counts;
      const auto verb = tool_verb(*tool);
      const auto count = std::ranges::find_if(counts, [verb](const auto& count) { return count.first == verb; });
      if (count != counts.end()) {
        ++count->second;
      } else {
        counts.emplace_back(verb, 1);
      }
    }
  }
  const bool has_heading = has_summary || expanded;
  if (has_heading) {
    start_entry(first);
    compact_headings_.push_back(first);
    const auto marker = std::format("{} ", expanded ? glyph::EXPANDED : glyph::COLLAPSED);
    const std::string indent(string_width(marker), ' ');
    const auto separator = std::format(" {}", glyph::ACTIVITY_SUMMARY_SEPARATOR);
    std::string_view prefix = marker;
    if (!has_summary) wrap(rows_, "Activity", width, StyleRole::Secondary, prefix);
    for (const auto& [outcome, label, role, counts] : summaries) {
      if (counts.empty()) continue;
      std::string text = std::string(label) + separator;
      for (const auto& [verb, count] : counts) {
        text += ' ';
        text += verb;
        text += '(';
        text += std::to_string(count);
        text += ')';
      }
      const auto first_row = rows_.size();
      wrap(rows_, text, width, StyleRole::Plain, prefix);
      if (first_row < rows_.size()) {
        auto& heading_row = rows_[first_row];
        const auto label_start = heading_row.copy_prefix;
        const auto label_end = std::min(label_start + label.size(), heading_row.text.size());
        if (label_end > label_start) {
          heading_row.spans.push_back({label_start, label_end - label_start, StyleRole::ActivitySummaryLabel});
        }
        const auto counts_start = label_end + separator.size() + 1;
        if (counts_start < heading_row.text.size()) {
          heading_row.spans.push_back({counts_start, heading_row.text.size() - counts_start, role});
        }
        for (auto row = first_row + 1; row < rows_.size(); ++row) rows_[row].role = role;
      }
      prefix = indent;
    }
    auto& layout = entry_rows_.back();
    layout.heading_height = static_cast<int>(rows_.size() - layout.heading);
  }
  auto running = active.begin();
  for (auto index = first; index < end; ++index) {
    const bool heading_started = has_heading && index == first;
    if (expanded) {
      if (!heading_started) entry_rows_.push_back({rows_.size(), rows_.size()});
      render_details(index, width, true, true);
    } else if (running != active.end() && running->first == index) {
      if (!heading_started) start_entry(index);
      rows_.push_back(describe_tool_heading(std::get<ToolCall>(entries[index]), glyph::ACTIVITY_HEADING,
                                            std::move(running->second), width));
      ++running;
    } else if (index + 1 == entries.size() && std::holds_alternative<acp_v1::ThoughtGroup>(entries[index])) {
      if (!heading_started) start_entry(index);
      compact_thought_heading_ = index;
      compact_headings_.push_back(index);
      render_details(index, width, compact_thought_expanded_);
    } else if (!heading_started) {
      entry_rows_.push_back({rows_.size(), rows_.size()});
    }
  }
}

void Transcript::render_message(const Message& message, int width) {
  switch (message.role) {
    case Message::Role::User:
      wrap(rows_, message.text, width, StyleRole::UserMessage, std::format("{} ", glyph::USER_MESSAGE_MARKER));
      rows_.push_back({.text = {}, .role = StyleRole::UserMessage});
      break;
    case Message::Role::Agent:
    case Message::Role::Thought:
      std::unreachable();
    case Message::Role::System:
      wrap(rows_, message.text, width, StyleRole::Warning, std::format("{} ", glyph::SYSTEM_MESSAGE_MARKER));
      break;
  }
}

void Transcript::render_details(std::size_t index, int width, bool expanded, bool nested) {
  const auto& entry = content_.entries()[index];
  const bool compact = detail_level_ == TranscriptDetailLevel::Compact;
  const auto* interaction = std::get_if<acp_v1::InteractionEntry>(&entry);
  const bool toggleable = !compact || interaction || compact_thought_heading_ == index;
  const auto arrow = toggleable ? (expanded ? glyph::EXPANDED : glyph::COLLAPSED) : glyph::ACTIVITY_HEADING;
  const int heading_indent = nested ? std::min(2, std::max(0, width - 4)) : 0;
  width -= heading_indent;
  const int indent = std::min(4, std::max(0, width - 4));
  const int inner_width = width - indent;
  const auto heading = rows_.size();
  if (const auto* group = std::get_if<acp_v1::ThoughtGroup>(&entry)) {
    rows_.push_back(thought_heading(*group, arrow, width, expanded));
    if (expanded) {
      const auto bullet = std::format("{} ", glyph::THINKING_BULLET);
      const auto prefix = inner_width >= string_width(bullet) + 2 ? std::string_view(bullet) : std::string_view{};
      for (const auto& message : group->messages) {
        wrap(rows_, message.text, inner_width, StyleRole::Thinking, prefix);
      }
    }
  } else if (const auto* tool = std::get_if<ToolCall>(&entry)) {
    const auto counterpart = command_counterpart(tool->source);
    const bool paired = counterpart && content_.tool_index({*counterpart, tool->tool_call_id}).has_value();
    rows_.push_back(describe_tool_heading(*tool, arrow, tool_heading_status(*tool), width, paired));
    if (expanded) {
      describe_tool(rows_, *tool, inner_width);
      const auto body = heading + 1;
      const auto count = rows_.size() - body;
      if (count > INLINE_TOOL_LINES) {
        const auto omitted = count - INLINE_TOOL_LINES + 1;
        rows_.erase(rows_.begin() + body, rows_.begin() + body + omitted - 1);
        rows_[body] = {fit_head(std::format("{} {} earlier lines {} M-x tools", glyph::TOOL_OUTPUT_OMISSION, omitted,
                                            glyph::DETAIL_SEPARATOR),
                                inner_width),
                       StyleRole::Secondary};
      }
    }
  } else if (interaction) {
    if (compact) compact_headings_.push_back(index);
    using enum acp_v1::InteractionId::Kind;
    const auto kind = interaction->request.id.kind;
    const auto title = kind == Permission ? "Permission request" : kind == Form ? "Elicitation" : "URL elicitation";
    const auto role = kind == Permission ? StyleRole::Permission : StyleRole::Elicitation;
    const auto outcome = interaction_outcome(*interaction);
    rows_.push_back(
        {fit_head(std::format("{} {} {} {}", arrow, title, glyph::DETAIL_SEPARATOR, outcome), width), role});
    if (expanded) {
      if (const auto* permission = std::get_if<acp_v1::PermissionRequest>(&interaction->request.context)) {
        describe_permission(rows_, *permission, inner_width);
      } else {
        const auto& context = std::get<std::string>(interaction->request.context);
        wrap(rows_, kind == Url ? "Host  " + context : context, inner_width);
      }
      if (interaction->response) {
        if (const auto& option = interaction->response->option) {
          wrap(rows_, "Choice  " + permission_value(option->name) + " [" + permission_label(option->kind) + "]",
               inner_width);
        }
      }
      const auto* response = interaction->response ? &*interaction->response : nullptr;
      const auto& labels = interaction->request.field_labels;
      std::size_t answer = 0;
      for (std::size_t field = 0; field < labels.size(); ++field) {
        auto label = permission_label(labels[field]);
        if (response && answer < response->fields.size() && response->fields[answer].field == field) {
          const auto& value = response->fields[answer++].value;
          label += "  " + (value ? interaction_value(*value) : "[redacted]");
        }
        wrap(rows_, label, inner_width);
      }
    }
  } else {
    const auto& compaction = std::get<acp_v1::Compaction>(entry);
    rows_.push_back(describe_section_heading(arrow, "Context compaction", compaction.status, width));
    if (expanded && compaction.summary) {
      for (const auto& block : *compaction.summary) wrap(rows_, block, inner_width);
    }
    if ((expanded || compact) && compaction.error && !compaction.error->empty()) {
      wrap(rows_, *compaction.error, inner_width, StyleRole::Error);
    }
  }
  if (expanded && rows_.size() == heading + 1) wrap(rows_, "No details reported", inner_width, StyleRole::Secondary);
  if (heading_indent > 0) {
    auto& row = rows_[heading];
    row.text.insert(0, heading_indent, ' ');
    for (auto& span : row.spans) span.offset += heading_indent;
  }
  for (auto row = heading + 1; row < rows_.size(); ++row) rows_[row].text.insert(0, indent + heading_indent, ' ');
}

}  // namespace mitten::tui
