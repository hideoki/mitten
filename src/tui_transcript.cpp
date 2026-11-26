#include "tui_transcript.hpp"

#include <algorithm>
#include <charconv>
#include <ftxui/screen/string.hpp>
#include <ftxui/screen/terminal.hpp>
#include <iterator>
#include <utility>

#include "line_diff.hpp"

namespace mitten::tui::tool_detail {

struct Input {
  std::optional<std::string> command;
  std::optional<std::string> cmd;
};

struct Output {
  std::optional<int> exit_code;
  std::optional<int> snake_case_exit_code;
};

}  // namespace mitten::tui::tool_detail

template <>
struct glz::meta<mitten::tui::tool_detail::Output> {
  using T = mitten::tui::tool_detail::Output;
  static constexpr auto value = object("exitCode", &T::exit_code, "exit_code", &T::snake_case_exit_code);
};

namespace mitten::tui {

using namespace ftxui;

using acp_v1::ActivityKind;
using acp_v1::Message;
using acp_v1::ToolCall;

namespace {

constexpr std::string_view REPLY_PREFIX = "* ";
constexpr std::size_t INLINE_TOOL_LINES = 12;

bool search_equal(char a, char b) {
  const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; };
  return lower(a) == lower(b);
}

bool is_user_message(const acp_v1::TranscriptContent::Entry& entry) {
  const auto* message = std::get_if<Message>(&entry);
  return message && message->role == Message::Role::User;
}

Color user_message_background() {
  const auto palette = Terminal::ColorSupport();
  if (palette >= Terminal::Palette256) return Color::Grey15;
  if (palette == Terminal::Palette16) return Color::GrayDark;
  return Color::Default;
}

struct HeadingStatus {
  std::string text;
  Color color;
};

HeadingStatus section_status(std::string_view status) {
  if (status == "pending") return {"· pending", MUTED};
  if (status == "in_progress" || status == "running") return {"… running", ATTENTION};
  if (status == "completed") return {"✓ completed", Color::GreenLight};
  if (status == "failed") return {"✗ failed", Color::RedLight};
  if (status == "cancelled") return {"× cancelled", MUTED};
  return {display_text(status, false), MUTED};
}

HeadingStatus exit_status(int code, bool failed = false) {
  if (failed && code == 0) return {"✗ failed (exit 0)", Color::RedLight};
  const bool success = code == 0;
  return {(success ? "✓ exit " : "✗ exit ") + std::to_string(code), success ? Color::GreenLight : Color::RedLight};
}

HeadingStatus tool_heading_status(const ToolCall& tool) {
  const auto status = activity_status(tool);
  if (tool.source == ActivityKind::Terminal) {
    // The client represents terminal exit status as "exited (code) signal", with either field optional.
    const std::string_view value(status);
    if (const auto close = value.find(')', 8); value.starts_with("exited (") && close != value.npos) {
      const auto number = value.substr(8, close - 8);
      int code = 0;
      const auto [end, error] = std::from_chars(number.data(), number.data() + number.size(), code);
      if (error == std::errc{} && end == number.data() + number.size()) {
        const auto suffix = value.substr(close + 1);
        if (suffix.empty()) return exit_status(code);
        return {"✗ exit " + std::to_string(code) + display_text(suffix, false), Color::RedLight};
      }
    } else if (value.starts_with("exited ") && !value.starts_with("exited (")) {
      return {"✗ " + display_text(value.substr(7), false), Color::RedLight};
    }
  }
  if (tool.kind == "execute" && tool.raw_output && (status == "completed" || status == "failed")) {
    if (const auto result = rpc::read<tool_detail::Output>(tool.raw_output->str)) {
      const auto code = result->exit_code ? result->exit_code : result->snake_case_exit_code;
      if (code) return exit_status(*code, status == "failed");
    }
  }
  return section_status(status);
}

struct ToolHeading {
  std::string_view verb;
  std::string title;
};

std::optional<ActivityKind> command_counterpart(ActivityKind source) {
  if (source == ActivityKind::Tool) return ActivityKind::Terminal;
  if (source == ActivityKind::Terminal) return ActivityKind::Tool;
  return std::nullopt;
}

std::string_view tool_verb(const ToolCall& tool, std::string_view title, bool paired) {
  if (tool.source == ActivityKind::Terminal) return paired ? "Call" : "Run";
  if (tool.source != ActivityKind::Tool) return {};
  if (tool.kind == "execute") return paired ? "Call" : "Run";
  if (tool.kind == "read") return title == "List" || title.starts_with("List ") ? "List" : "Read";
  if (tool.kind == "write") return "Write";
  if (tool.kind == "edit") return "Edit";
  if (tool.kind == "delete") return "Delete";
  if (tool.kind == "move") return "Move";
  if (tool.kind == "search") return "Search";
  if (tool.kind == "fetch") return "Fetch";
  if (tool.kind == "think") return "Think";
  if (tool.kind == "switch_mode") return "Switch";
  return "Call";
}

ToolHeading tool_heading(const ToolCall& tool, bool paired) {
  const std::string_view title = tool.title ? *tool.title : std::string_view{};
  const auto verb = tool_verb(tool, title, paired);
  if (tool.source == ActivityKind::Tool && tool.kind == "execute" && tool.raw_input) {
    if (const auto input = rpc::read<tool_detail::Input>(tool.raw_input->str)) {
      if (input->command && !input->command->empty()) return {verb, *input->command};
      if (input->cmd && !input->cmd->empty()) return {verb, *input->cmd};
    }
  }
  if (title.empty()) {
    return {verb, verb.empty() ? std::string(activity_label(tool.source)) + " " + tool.tool_call_id : tool.tool_call_id};
  }
  if (tool.source != ActivityKind::Tool) return {verb, std::string(title)};
  constexpr std::string_view READ_FILE_PREFIX = "Read file ";
  if (verb == "Read" && title.starts_with(READ_FILE_PREFIX)) {
    return {verb, std::string(title.substr(READ_FILE_PREFIX.size()))};
  }
  if (title == verb) return {verb, {}};
  if (!verb.empty() && title.starts_with(verb) && title[verb.size()] == ' ') {
    return {verb, std::string(title.substr(verb.size() + 1))};
  }
  return {verb, std::string(title)};
}

Row section_heading(std::string_view arrow, std::string_view title, HeadingStatus status, int width,
                    std::string_view verb = {}) {
  Row heading{.text = std::string(arrow), .color = status.color, .bold = true};
  if (width <= 2) return heading;
  heading.text += ' ';
  const auto append_status = [&](std::string_view label) {
    if (!verb.empty()) heading.status_offset = heading.text.size();
    heading.text += label;
  };
  const int available = width - 2;
  const int verb_width = string_width(verb);
  const int min_title_width = std::max(2, verb_width);
  if (available < min_title_width + 3) {
    append_status(fit_head(std::move(status.text), available));
    return heading;
  }
  const auto label = fit_head(std::move(status.text), available - min_title_width - 2);
  const int title_width = available - 2 - string_width(label) - (verb.empty() ? 0 : verb_width + 1);
  if (!verb.empty()) {
    heading.action_label = {heading.text.size(), verb.size()};
    heading.text += verb;
    heading.bold = false;
  }
  if (title_width > 0 && !title.empty()) {
    if (!verb.empty()) heading.text += ' ';
    heading.text += fit_head(display_text(title, false), title_width);
  }
  heading.text += "  ";
  append_status(label);
  return heading;
}

void describe_diff(std::vector<Row>& rows, std::string_view before, std::string_view after, int width) {
  const auto diff = line_diff(before, after);
  const auto mark_unterminated = [&](std::string_view text) {
    if (!text.empty() && !text.ends_with('\n')) {
      wrap(rows, "\\ No newline at end of file", width, MUTED);
    }
  };
  if (!diff) {
    wrap(rows, "Before", width, ATTENTION, true);
    wrap(rows, before, width);
    mark_unterminated(before);
    wrap(rows, "After", width, ACCENT, true);
    wrap(rows, after, width);
    mark_unterminated(after);
    return;
  }
  for (const auto& [kind, line] : *diff) {
    auto text = line;
    if (text.ends_with('\n')) text.remove_suffix(1);
    switch (kind) {
      case DiffLine::Kind::Context:
        wrap(rows, "  " + std::string(text), width, MUTED);
        break;
      case DiffLine::Kind::Removed:
        wrap(rows, "- " + std::string(text), width, Color::RedLight);
        break;
      case DiffLine::Kind::Added:
        wrap(rows, "+ " + std::string(text), width, Color::GreenLight);
        break;
    }
    mark_unterminated(line);
  }
}

void describe_file_changes(std::vector<Row>& rows, const acp_v1::ToolContent& diff, int width) {
  for (const auto& change : *diff.changes) {
    auto label = change.operation;
    if (change.file_type) label += " (" + *change.file_type + ")";
    if (change.old_path) label += "  " + *change.old_path + " →";
    wrap(rows, label + "  " + change.path, width, ATTENTION);
  }
  if (diff.patch && diff.patch->format == "git_patch") wrap(rows, diff.patch->text, width);
}

}  // namespace

std::string_view activity_label(ActivityKind kind) {
  switch (kind) {
    case ActivityKind::Tool:
      return "Tool";
    case ActivityKind::Terminal:
      return "Terminal";
    case ActivityKind::Subagent:
      return "Subagent";
    case ActivityKind::Unknown:
      return "Activity";
  }
  return "Activity";
}

std::string activity_status(const ToolCall& tool) {
  if (tool.status) return *tool.status;
  if (tool.source == ActivityKind::Tool) return "pending";
  return tool.source == ActivityKind::Terminal ? "running" : "unknown";
}

void describe_tool(std::vector<Row>& rows, const ToolCall& tool, int width) {
  if (tool.kind) {
    wrap(rows, "Kind  " + *tool.kind, width, MUTED);
  }
  if (tool.locations) {
    for (const auto& location : *tool.locations) {
      const auto suffix = location.line ? ":" + std::to_string(*location.line) : "";
      wrap(rows, location.path + suffix, width);
    }
  }
  if (tool.raw_input) {
    wrap(rows, tool.raw_input->str, width);
  }
  if (tool.raw_output) {
    wrap(rows, "Output", width, MUTED, true);
    const auto text = rpc::read<std::string>(tool.raw_output->str);
    wrap(rows, text ? *text : tool.raw_output->str, width);
  }
  if (tool.terminal_output && !tool.terminal_output->empty()) wrap(rows, *tool.terminal_output, width);
  if (tool.content) {
    for (auto next = tool.content->begin(); next != tool.content->end();) {
      const auto& item = *next++;
      if (item.path) {
        wrap(rows, *item.path, width);
      }
      if (item.type == "terminal" && item.terminal_id) wrap(rows, "Terminal  " + *item.terminal_id, width, MUTED);
      if (item.content && item.content->text) {
        auto text = *item.content->text;
        while (tool.join_content_text && next != tool.content->end() && next->type == "content" && next->content &&
               next->content->type == "text" && next->content->text) {
          text += *next++->content->text;
        }
        wrap(rows, text, width);
      }
      if (item.type == "diff" && item.changes) {
        describe_file_changes(rows, item, width);
      } else if (item.type == "diff" && item.new_text) {
        const std::string_view before = item.old_text ? *item.old_text : std::string_view{};
        describe_diff(rows, before, *item.new_text, width);
      }
    }
  }
}

void Transcript::add(acp_v1::Event event) {
  const auto previous_size = content_.entries().size();
  const bool user_message =
      std::holds_alternative<Message>(event) && std::get<Message>(event).role == Message::Role::User;
  const auto [index, append] = content_.add(std::move(event));
  if (content_.entries().size() != previous_size) {
    if (user_message) preview_prompt_ = index;
    if (const auto* tool = std::get_if<ToolCall>(&content_.entries()[index])) {
      if (const auto counterpart = command_counterpart(tool->source)) {
        if (const auto paired = content_.tool_index({*counterpart, tool->tool_call_id})) invalidate(*paired);
      }
    }
    return;
  }
  if (append && *append == std::get<Message>(content_.entries()[index]).text.size()) return;
  if (append && pending_append_ && pending_append_->entry == index) return;
  if (append && index < row_offsets_.size() &&
      std::get<Message>(content_.entries()[index]).role == Message::Role::Agent) {
    const auto end = index + 1 < row_offsets_.size() ? row_offsets_[index + 1] : rows_.size();
    if (end > heading_row(index)) {
      rows_.resize(end);
      row_offsets_.resize(index + 1);
      pending_append_ = PendingAppend{index, *append};
      return;
    }
  }
  invalidate(index);
}

void Transcript::scroll(int lines) {
  leave_details();
  scroll_anchor_.reset();
  const int next = std::clamp(top_.value_or(rendered_bottom_) + lines, 0, rendered_bottom_);
  top_ = next < rendered_bottom_ ? std::optional{next} : std::nullopt;
}

void Transcript::follow() {
  leave_details();
  top_.reset();
  scroll_anchor_.reset();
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

bool Transcript::select_details() {
  if (content_.detail_entries().empty()) return false;
  if (selected_details_) return true;
  if (visible_details_.empty()) {
    const auto next = std::ranges::upper_bound(content_.detail_entries(), viewport_entry_);
    selected_details_ = next == content_.detail_entries().begin() ? *next : *std::prev(next);
  } else {
    selected_details_ = visible_details_.back().entry;
  }
  top_ = rendered_top_;
  return true;
}

void Transcript::move_details(int direction) {
  if (!selected_details_) return;
  const auto current = std::ranges::lower_bound(content_.detail_entries(), *selected_details_);
  const auto offset = std::clamp(current - content_.detail_entries().begin() + direction, std::ptrdiff_t{0},
                                 std::ssize(content_.detail_entries()) - 1);
  const auto target = content_.detail_entries()[offset];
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
  if (selected_details_) selected_details_ = heading->entry;
  toggle_details(heading->entry);
  return true;
}

void Transcript::toggle_details(std::size_t entry) {
  if (expanded_.erase(entry) == 0) expanded_.insert(entry);
  const auto heading = std::ranges::find(visible_details_, entry, &DetailsHeading::entry);
  scroll_anchor_ = heading != visible_details_.end() ? *heading : DetailsHeading{entry, height_ - 1, 0};
  invalidate(entry);
}

TranscriptLinks Transcript::file_links() const {
  TranscriptLinks result;
  const auto is_reply = [](const auto& event) {
    const auto* message = std::get_if<Message>(&event);
    return message && message->role == Message::Role::Agent;
  };
  const auto top = static_cast<std::size_t>(rendered_top_);
  const auto viewport_end = top + height_;
  std::size_t reply = content_.entries().size();
  auto end = rows_.size();
  for (auto index = row_offsets_.size(); index > 0 && end > top; --index) {
    const auto start = heading_row(index - 1);
    if (start < viewport_end && is_reply(content_.entries()[index - 1])) {
      reply = index - 1;
      break;
    }
    end = row_offsets_[index - 1];
  }
  if (reply == content_.entries().size()) {
    const auto latest = std::find_if(content_.entries().rbegin(), content_.entries().rend(), is_reply);
    if (latest != content_.entries().rend())
      reply = static_cast<std::size_t>(latest.base() - content_.entries().begin() - 1);
  }

  for (std::size_t index = 0; index < content_.entries().size(); ++index) {
    const auto* message = std::get_if<Message>(&content_.entries()[index]);
    if (!message || (message->role != Message::Role::Agent && message->role != Message::Role::User)) continue;
    auto links = markdown_file_links(message->text);
    if (index == reply) {
      result.reply_start = result.entries.size();
      result.reply_count = links.size();
      if (!links.empty() && index < row_offsets_.size()) {
        const auto start = heading_row(index);
        if (top > start) {
          const auto visible = std::ranges::partition_point(links, [&](const MarkdownFileLink& link) {
            std::vector<Row> prefix;
            wrap(prefix, std::string_view(message->text).substr(0, link.offset + 1), width_, Color::Default, false,
                 REPLY_PREFIX);
            return start + prefix.size() <= top;
          });
          result.selected = static_cast<int>(std::min(visible, links.end() - 1) - links.begin());
        }
      }
    }
    result.entries.insert(result.entries.end(), std::make_move_iterator(links.begin()),
                          std::make_move_iterator(links.end()));
  }
  return result;
}

std::vector<Row> Transcript::prompt_preview(int width, int height, int top) const {
  if (!preview_prompt_ || height < 2) return {};
  const auto index = *preview_prompt_;
  const auto first = heading_row(index);
  // The last row of a user message is its blank separator.
  const auto end = (index + 1 < row_offsets_.size() ? row_offsets_[index + 1] : rows_.size()) - 1;
  if (first == end || end > static_cast<std::size_t>(top)) return {};

  const auto limit = static_cast<std::size_t>(std::min(2, height - 1));
  const auto last = std::min(first + limit, end);
  std::vector<Row> preview(rows_.begin() + first, rows_.begin() + last);
  if (last < end) preview.back().text += "…";
  for (auto& row : preview) {
    row.text = fit_head(std::move(row.text), width);
    row.color = ACCENT;
  }
  return preview;
}

Element Transcript::render(int width, int height, bool working) {
  if (width != width_) {
    width_ = width;
    invalidate(0);
  }
  const auto append = std::exchange(pending_append_, std::nullopt);
  if (append) {
    const auto& message = std::get<Message>(content_.entries()[append->entry]);
    const auto suffix = std::string_view(message.text).substr(append->offset);
    if (!append_wrapped(rows_, heading_row(append->entry), suffix, width, REPLY_PREFIX)) invalidate(append->entry);
  }
  const auto& entries = content_.entries();
  const bool rows_changed = append.has_value() || row_offsets_.size() < entries.size();
  const auto user_background = user_message_background();
  for (auto index = row_offsets_.size(); index < entries.size(); ++index) {
    row_offsets_.push_back(rows_.size());
    const auto background = is_user_message(entries[index]) ? user_background : Color::Default;
    if (has_leading_separator(index)) {
      rows_.push_back({.text = {}, .background = background});
    }
    if (const auto* message = std::get_if<Message>(&entries[index])) {
      render_message(*message, width, background);
    } else if (const auto* notice = std::get_if<acp_v1::Notice>(&entries[index])) {
      const bool error = notice->severity == "error";
      const bool warning = notice->severity == "warning";
      const auto prefix = error ? "Error · " : warning ? "Warning · " : "Notice · ";
      wrap(rows_, prefix + notice->title, width, error ? Color::RedLight : warning ? ATTENTION : ACCENT, true);
      if (notice->description) wrap(rows_, *notice->description, width);
    } else {
      render_details(index, width);
    }
  }

  if (search_) update_search(rows_changed);
  const auto match = search_ ? search_->match : std::nullopt;
  const int highlighted = !search_ && selected_details_ ? static_cast<int>(heading_row(*selected_details_)) : -1;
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
      const int last_heading_row = body_height - (expanded_.contains(entry) ? 2 : 1);
      const int anchor_row = std::clamp(row - preview_height, 0, std::max(0, last_heading_row));
      // Allow empty space below the end so collapsing a section can keep its heading in place.
      top = std::max(0, static_cast<int>(heading_row(entry)) - anchor_row);
    }
    if (match) top = std::clamp(top, std::max(0, match->row - body_height + 1), match->row);
    if (highlighted >= 0) top = std::clamp(top, std::max(0, highlighted - body_height + 1), highlighted);
    return top;
  };

  // Decide whether to pin the prompt before reserving space for its preview.
  const int unpinned_top = view_top(0);
  const auto preview = working ? prompt_preview(width, height, unpinned_top) : std::vector<Row>{};
  const int preview_height = static_cast<int>(preview.size());
  height_ = height - preview_height;
  rendered_bottom_ = bottom_for(height_);
  const int top = preview_height ? view_top(preview_height) : unpinned_top;
  if (!search_) top_ = selected_details_ || scroll_anchor_ || top != rendered_bottom_ ? std::optional{top} : std::nullopt;
  rendered_top_ = top;

  visible_details_.clear();
  const auto after_top = std::ranges::upper_bound(row_offsets_, static_cast<std::size_t>(top));
  const auto first = after_top == row_offsets_.begin() ? after_top : std::prev(after_top);
  viewport_entry_ = static_cast<std::size_t>(first - row_offsets_.begin());
  auto entry = std::ranges::lower_bound(content_.detail_entries(), viewport_entry_);
  for (; entry != content_.detail_entries().end(); ++entry) {
    const auto heading = heading_row(*entry);
    const int row = static_cast<int>(heading) - top;
    if (row >= height_) break;
    if (row >= 0) visible_details_.push_back({*entry, row + preview_height, string_width(rows_[heading].text)});
  }
  auto body = render_rows(rows_, top, height_, highlighted, highlighted + 1, match);
  if (preview_height) {
    return vbox({render_rows(preview, 0, preview_height), std::move(body)}) | reflect(box_);
  }
  return body | reflect(box_);
}

bool Transcript::has_leading_separator(std::size_t index) const {
  const auto& entries = content_.entries();
  // A user message supplies the separator for the entry that follows it.
  return index == 0 ? is_user_message(entries.front()) : !is_user_message(entries[index - 1]);
}

std::size_t Transcript::heading_row(std::size_t index) const {
  return row_offsets_[index] + has_leading_separator(index);
}

void Transcript::invalidate(std::size_t index) {
  if (pending_append_ && pending_append_->entry >= index) pending_append_.reset();
  if (index < row_offsets_.size()) {
    rows_.resize(row_offsets_[index]);
    row_offsets_.resize(index);
  }
}

void Transcript::render_message(const Message& message, int width, Color background) {
  std::string_view prefix;
  Color color = Color::Default;
  switch (message.role) {
    case Message::Role::User:
      prefix = "> ";
      if (background != Color::Default) color = Color::White;
      break;
    case Message::Role::Agent:
      prefix = REPLY_PREFIX;
      break;
    case Message::Role::Thought:
      std::unreachable();
    case Message::Role::System:
      prefix = "! ";
      color = ATTENTION;
      break;
  }
  const auto first = rows_.size();
  wrap(rows_, message.text, width, color, false, prefix);
  if (message.role == Message::Role::User) {
    for (auto index = first; index < rows_.size(); ++index) rows_[index].background = background;
    rows_.push_back({.text = {}, .background = background});
  }
}

void Transcript::render_details(std::size_t index, int width) {
  const bool expanded = expanded_.contains(index);
  const std::string_view arrow = expanded ? "▾" : "▸";
  const int indent = std::min(4, std::max(0, width - 4));
  const int inner_width = width - indent;
  const auto heading = rows_.size();
  if (const auto* group = std::get_if<acp_v1::ThoughtGroup>(&content_.entries()[index])) {
    std::string title = std::string(arrow) + " Thinking(" + std::to_string(group->messages.size()) + ")";
    if (!expanded && width - string_width(title) > 2) {
      const auto preview = display_text(group->messages.back().text, false);
      if (!preview.empty()) title += "  " + preview;
    }
    rows_.push_back({width == 1 ? std::string(arrow) : fit_head(std::move(title), width), MUTED, true});
    if (expanded) {
      for (const auto& message : group->messages) {
        wrap(rows_, message.text, inner_width, MUTED, false, inner_width >= 4 ? "• " : "");
      }
    }
  } else if (const auto* tool = std::get_if<ToolCall>(&content_.entries()[index])) {
    const auto counterpart = command_counterpart(tool->source);
    const bool paired = counterpart && content_.tool_index({*counterpart, tool->tool_call_id}).has_value();
    const auto label = tool_heading(*tool, paired);
    rows_.push_back(section_heading(arrow, label.title, tool_heading_status(*tool), width, label.verb));
    if (expanded) {
      describe_tool(rows_, *tool, inner_width);
      const auto body = heading + 1;
      const auto count = rows_.size() - body;
      if (count > INLINE_TOOL_LINES) {
        const auto omitted = count - INLINE_TOOL_LINES + 1;
        rows_.erase(rows_.begin() + body, rows_.begin() + body + omitted - 1);
        rows_[body] = {fit_head("… " + std::to_string(omitted) + " earlier lines · M-x tools", inner_width), MUTED};
      }
    }
  } else {
    const auto& compaction = std::get<acp_v1::Compaction>(content_.entries()[index]);
    rows_.push_back(section_heading(arrow, "Context compaction", section_status(compaction.status), width));
    if (expanded && compaction.summary) {
      for (const auto& block : *compaction.summary) wrap(rows_, block, inner_width);
    }
    if (expanded && compaction.error && !compaction.error->empty()) {
      wrap(rows_, *compaction.error, inner_width, Color::RedLight);
    }
  }
  if (expanded && rows_.size() == heading + 1) wrap(rows_, "No details reported", inner_width, MUTED);
  for (auto row = heading + 1; row < rows_.size(); ++row) rows_[row].text.insert(0, indent, ' ');
}

}  // namespace mitten::tui
