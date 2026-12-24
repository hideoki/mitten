// Viewport, follow, search, detail selection, text selection, reply copy, links, and frame rendering. Row layout
// and its cache live in tui_transcript_layout.cpp.
#include "tui_transcript.hpp"

#include <algorithm>
#include <ftxui/screen/string.hpp>
#include <iterator>
#include <ranges>
#include <utility>

#include "tui_glyphs.hpp"

namespace mitten::tui {

using namespace ftxui;
using acp::Message;

namespace {

bool search_equal(char a, char b) {
  const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; };
  return lower(a) == lower(b);
}

}  // namespace

void Transcript::scroll(int lines) {
  clear_text_selection();
  if (search_) {
    const int top = search_->follow_output ? rendered_bottom_ : search_->paged_top.value_or(rendered_top_);
    search_->paged_top = std::clamp(top + lines, 0, rendered_bottom_);
    search_->follow_output = false;
    return;
  }
  reveal_selected_details_ = false;
  scroll_anchor_.reset();
  restore_viewport_ = false;
  const int next = std::clamp(top_.value_or(rendered_bottom_) + lines, 0, rendered_bottom_);
  top_ = next < rendered_bottom_ ? std::optional{next} : std::nullopt;
}

void Transcript::follow() {
  clear_text_selection();
  if (search_) {
    search_->follow_output = true;
    return;
  }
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
  search_->paged_top.reset();
  search_->follow_output = false;
}

bool Transcript::resume_search(bool forward, std::string_view query) {
  if (!start_search(forward)) return false;
  search_->query = query;
  search_->edited = true;
  // Scrolling away starts the search from the visible rows again.
  if (last_match_ && last_match_->row >= search_->first_visible && last_match_->row <= search_->last_visible) {
    search_->match = last_match_;
    search_->repeat = true;
  }
  return true;
}

void Transcript::edit_search(std::string query) {
  search_->query = std::move(query);
  search_->edited = true;
  search_->paged_top.reset();
  search_->follow_output = false;
}

std::string Transcript::search_hint() const {
  const auto direction = search_->forward ? "Forward" : "Backward";
  const auto status = !search_->query.empty() && !search_->match ? " (no match)" : "";
  return std::string(direction) + " transcript search" + status + " · " + display_text(search_->query, false) +
         " · C-s/C-r repeat · Enter keep · Esc cancel";
}

void Transcript::finish_search(bool keep_position) {
  if (keep_position && (search_->match || search_->paged_top || search_->follow_output)) {
    top_ = search_->follow_output ? std::nullopt : std::optional{search_->paged_top.value_or(rendered_top_)};
    scroll_anchor_.reset();
    restore_viewport_ = false;
    leave_details();
    last_match_ = search_->match;
  }
  search_.reset();
}

std::optional<RowMatch> Transcript::find_match(int row, std::size_t offset, bool forward,
                                               std::string_view query) const {
  if (!forward) row = std::min(row, static_cast<int>(rows_.size()) - 1);
  for (; row >= 0 && row < std::ssize(rows_); row += forward ? 1 : -1) {
    const std::string_view line = rows_[row].text;
    const auto pos = std::min(offset, line.size());
    const auto part = forward ? line.substr(pos) : line.substr(0, pos);
    const auto found =
        forward ? std::ranges::search(part, query, search_equal) : std::ranges::find_end(part, query, search_equal);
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
  const auto offset = current
                          ? forward ? current->offset + repeat : current->offset + (repeat ? 0 : search.query.size())
                      : forward ? 0
                                : std::string_view::npos;
  search.match = find_match(row, offset, forward, search.query);
  if (!search.match) {
    search.match = find_match(forward ? 0 : static_cast<int>(rows_.size()) - 1, forward ? 0 : std::string_view::npos,
                              forward, search.query);
  }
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
  reveal_selected_details_ = true;
  return true;
}

void Transcript::move_details(int direction) {
  if (!selected_details_) return;
  const auto& headings = detail_headings();
  if (headings.empty()) return;
  const auto current = std::ranges::lower_bound(headings, *selected_details_);
  const auto offset = std::clamp(current - headings.begin() + direction, std::ptrdiff_t{0}, std::ssize(headings) - 1);
  const auto target = headings[offset];
  reveal_selected_details_ = true;
  if (target == *selected_details_) return;
  selected_details_ = target;
  if (!std::ranges::contains(visible_details_, target, &DetailsHeading::entry)) scroll_anchor_.reset();
}

void Transcript::toggle_selected_details() {
  if (!selected_details_) return;
  if (std::exchange(reveal_selected_details_, true) ||
      std::ranges::contains(visible_details_, *selected_details_, &DetailsHeading::entry))
    toggle_details(*selected_details_);
}

bool Transcript::toggle_details_at(int x, int y) {
  if (!box_.Contain(x, y)) return false;
  const auto heading = std::ranges::find(visible_details_, y - box_.y_min, &DetailsHeading::row);
  if (heading == visible_details_.end() || x - box_.x_min >= heading->width) return false;
  if (!toggle_details(heading->entry)) return false;
  if (selected_details_) selected_details_ = heading->entry;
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
    if (top >= entry_end(*index))
      offset = reply.size();
    else if (top > entry_rows_[*index].heading)
      offset = rows_[top].source_offset;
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
    result.selected =
        static_cast<int>(reply ? std::max<std::size_t>(result.reply_start, 1) - 1 : result.entries.size() - 1);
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
  const bool rows_changed = update_layout(width);
  const auto& entries = content_.entries();
  const auto& headings = detail_headings();
  if (search_) update_search(rows_changed);
  const auto match = search_ ? search_->match : std::nullopt;
  const int highlighted =
      !search_ && selected_details_ ? static_cast<int>(entry_rows_[*selected_details_].heading) : -1;
  const auto* last_message = entries.empty() ? nullptr : std::get_if<Message>(&entries.back());
  const bool ends_with_user = last_message && last_message->role == Message::Role::User;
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
    if (search_ && search_->follow_output) return bottom;
    if (search_ && search_->paged_top) return std::min(*search_->paged_top, bottom);
    if (match) top = std::clamp(top, std::max(0, match->row - body_height + 1), match->row);
    if (highlighted >= 0 && reveal_selected_details_)
      top = std::clamp(top, std::max(0, highlighted - body_height + 1), highlighted);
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
    top_ = selected_details_ || scroll_anchor_ || top != rendered_bottom_ ? std::optional{top} : std::nullopt;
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

}  // namespace mitten::tui
