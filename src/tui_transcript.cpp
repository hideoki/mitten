#include "tui_transcript.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <limits>
#include <ranges>
#include <ftxui/screen/string.hpp>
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

enum class ToolOutcome { Succeeded, Failed, Cancelled, Finished, Active };

struct HeadingStatus {
  std::string text;
  StyleRole role;
  ToolOutcome outcome = ToolOutcome::Active;
};

struct ChangeCount {
  std::size_t added = 0;
  std::size_t removed = 0;
};

HeadingStatus section_status(std::string_view status) {
  if (status == "pending") return {"· pending", StyleRole::Secondary};
  if (status == "in_progress" || status == "running") return {"… running", StyleRole::ActivityRunning};
  if (status == "completed") return {"✓ completed", StyleRole::ActivitySucceeded, ToolOutcome::Succeeded};
  if (status == "failed") return {"✗ failed", StyleRole::Error, ToolOutcome::Failed};
  if (status == "cancelled") return {"× cancelled", StyleRole::Secondary, ToolOutcome::Cancelled};
  return {display_text(status, false), StyleRole::Secondary};
}

HeadingStatus exit_status(int code, bool failed = false) {
  if (failed && code == 0) return {"✗ failed (exit 0)", StyleRole::Error, ToolOutcome::Failed};
  const bool success = code == 0;
  return {(success ? "✓ exit " : "✗ exit ") + std::to_string(code),
          success ? StyleRole::ActivitySucceeded : StyleRole::Error,
          success ? ToolOutcome::Succeeded : ToolOutcome::Failed};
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
        return {"✗ exit " + std::to_string(code) + display_text(suffix, false), StyleRole::Error, ToolOutcome::Failed};
      }
    } else if (value.starts_with("exited ") && !value.starts_with("exited (")) {
      return {"✗ " + display_text(value.substr(7), false), StyleRole::Error, ToolOutcome::Failed};
    }
    if (value == "exited") return {"exited", StyleRole::Secondary, ToolOutcome::Finished};
  }
  if (tool.kind == "execute" && tool.raw_output && (status == "completed" || status == "failed")) {
    if (const auto result = rpc::read<tool_detail::Output>(tool.raw_output->str)) {
      const auto code = result->exit_code ? result->exit_code : result->snake_case_exit_code;
      if (code) return exit_status(*code, status == "failed");
    }
  }
  return section_status(status);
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
                    std::string_view verb = {}, std::optional<ChangeCount> changes = {}) {
  Row heading{.text = std::string(arrow), .role = status.role, .emphasized = true};
  if (width <= 2) return heading;
  heading.text += ' ';
  const auto append_status = [&](std::string_view label) {
    if (!verb.empty()) heading.spans.push_back({heading.text.size(), label.size(), StyleRole::ToolStatus});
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
  int title_width = available - 2 - string_width(label) - (verb.empty() ? 0 : verb_width + 1);
  std::string added;
  std::string removed;
  if (changes) {
    added = "+" + std::to_string(changes->added);
    removed = "-" + std::to_string(changes->removed);
    const int count_width = static_cast<int>(added.size() + removed.size()) + 3;
    if (title_width > count_width)
      title_width -= count_width - 1;
    else
      changes.reset();
  }
  if (!verb.empty()) {
    heading.spans.push_back({heading.text.size(), verb.size(), StyleRole::ToolAction});
    heading.text += verb;
    heading.emphasized = false;
  }
  if (title_width > 0 && !title.empty()) {
    if (!verb.empty()) heading.text += ' ';
    heading.text += fit_head(display_text(title, false), title_width);
  }
  if (changes) {
    heading.text += '(';
    heading.spans.push_back({heading.text.size(), added.size(), StyleRole::DiffAdded});
    heading.text += added + ' ';
    heading.spans.push_back({heading.text.size(), removed.size(), StyleRole::DiffRemoved});
    heading.text += removed + ") ";
  } else {
    heading.text += "  ";
  }
  append_status(label);
  return heading;
}

Row thought_heading(const acp_v1::ThoughtGroup& group, std::string_view arrow, int width, bool expanded) {
  if (width == 1) return {std::string(arrow), StyleRole::Thinking, true};
  std::string title = std::string(arrow) + " Thinking(" + std::to_string(group.messages.size()) + ")";
  if (!expanded && width - string_width(title) > 2) {
    const auto preview = display_text(group.messages.back().text, false);
    if (!preview.empty()) title += "  " + preview;
  }
  return {fit_head(std::move(title), width), StyleRole::Thinking, true};
}

ChangeCount count_diff(const std::vector<DiffLine>& diff) {
  ChangeCount count;
  for (const auto& line : diff) {
    count.added += line.kind == DiffLine::Kind::Added;
    count.removed += line.kind == DiffLine::Kind::Removed;
  }
  return count;
}

std::string change_count(ChangeCount count) { return std::format("+{} -{}", count.added, count.removed); }

void wrap_diff_line(std::vector<Row>& rows, std::string_view line, std::string prefix, char marker, int width) {
  const auto role = marker == '+'   ? StyleRole::DiffAdded
                    : marker == '-' ? StyleRole::DiffRemoved
                                    : StyleRole::Secondary;
  if (string_width(prefix) + 4 > width) prefix.clear();
  prefix += marker;
  if (width > 1) prefix += ' ';
  if (width == 1) {
    wrap(rows, prefix, width, role);
    wrap(rows, line, width, role);
  } else {
    wrap(rows, line, width, role, prefix);
  }
}

void describe_diff(std::vector<Row>& rows, std::string_view path, std::string_view before, std::string_view after,
                   int width) {
  const auto diff = line_diff(before, after);
  const auto mark_unterminated = [&](std::string_view text) {
    if (!text.empty() && !text.ends_with('\n')) {
      wrap(rows, "\\ No newline at end of file", width, StyleRole::Secondary);
    }
  };
  if (!diff) {
    if (!path.empty()) wrap(rows, path, width, StyleRole::Heading);
    wrap(rows, "Before", width, StyleRole::Warning, {}, true);
    wrap(rows, before, width);
    mark_unterminated(before);
    wrap(rows, "After", width, StyleRole::Heading);
    wrap(rows, after, width);
    mark_unterminated(after);
    return;
  }
  wrap(rows, (path.empty() ? std::string("Changes") : std::string(path)) + "  " + change_count(count_diff(*diff)),
       width, StyleRole::Heading);
  for (const auto& [kind, line] : *diff) {
    auto text = line;
    if (text.ends_with('\n')) text.remove_suffix(1);
    const char marker = kind == DiffLine::Kind::Added ? '+' : kind == DiffLine::Kind::Removed ? '-' : ' ';
    wrap_diff_line(rows, text, {}, marker, width);
    mark_unterminated(line);
  }
}

struct PatchRange {
  unsigned line;
  unsigned remaining;

  unsigned take() {
    --remaining;
    return line++;
  }
};

std::optional<PatchRange> patch_range(std::string_view text, char sign) {
  if (!text.starts_with(sign)) return {};
  const auto end = text.data() + text.size();
  unsigned line = 0;
  unsigned count = 1;
  auto [next, error] = std::from_chars(text.data() + 1, end, line);
  if (error != std::errc{}) return {};
  if (next != end && *next == ',') {
    const auto [count_end, count_error] = std::from_chars(next + 1, end, count);
    if (count_error != std::errc{}) return {};
    next = count_end;
  }
  if (next != end || (line == 0 && count != 0) || count > std::numeric_limits<unsigned>::max() - line) return {};
  return PatchRange{line, count};
}

template <typename Visitor>
std::optional<ChangeCount> visit_patch(std::string_view patch, Visitor visit) {
  std::optional<PatchRange> before, after;
  ChangeCount count;
  std::size_t number_width = 1;
  bool complete = true;
  bool has_hunk = false;
  const auto unfinished = [&] { return (before && before->remaining) || (after && after->remaining); };
  for (const auto part : patch | std::views::split('\n')) {
    const std::string_view line(part);
    if (line.starts_with("@@")) {
      complete = complete && !unfinished();
      before.reset();
      after.reset();
      if (line.starts_with("@@ -")) {
        const auto split = line.find(' ', 3);
        const auto end = line.find(" @@", split);
        if (split != line.npos && end != line.npos) {
          before = patch_range(line.substr(3, split - 3), '-');
          after = patch_range(line.substr(split + 1, end - split - 1), '+');
        }
      }
      has_hunk = true;
      complete = complete && before.has_value() && after.has_value();
      if (before && after) {
        number_width = std::to_string(std::max(before->line + before->remaining, after->line + after->remaining)).size();
      }
    } else if (before && after && !line.empty()) {
      const auto marker = line.front();
      const bool use_before = marker == ' ' || marker == '-';
      const bool use_after = marker == ' ' || marker == '+';
      if ((use_before || use_after) && (!use_before || before->remaining) && (!use_after || after->remaining)) {
        const auto old_number = use_before ? before->take() : 0;
        const auto new_number = use_after ? after->take() : 0;
        visit(line, old_number, new_number, number_width);
        count.added += marker == '+';
        count.removed += marker == '-';
        continue;
      }
      if (!line.starts_with("\\ No newline")) {
        complete = complete && !unfinished();
        before.reset();
        after.reset();
      }
    }
    visit(line, 0, 0, 0);
  }
  if (has_hunk && complete && !unfinished()) return count;
  return {};
}

void describe_patch(std::vector<Row>& rows, std::string_view patch, int width) {
  const auto first_row = rows.size();
  const auto count =
      visit_patch(patch, [&](std::string_view line, unsigned before, unsigned after, std::size_t digits) {
        if (before || after) {
          const auto old_number = before ? std::to_string(before) : "";
          const auto new_number = after ? std::to_string(after) : "";
          auto prefix = std::format("{:>{}} {:>{}} ", old_number, digits, new_number, digits);
          wrap_diff_line(rows, line.substr(1), std::move(prefix), line.front(), width);
        } else {
          wrap(rows, line, width, StyleRole::Secondary);
        }
      });
  if (count) {
    std::vector<Row> summary;
    wrap(summary, "Patch  " + change_count(*count), width, StyleRole::Heading);
    rows.insert(rows.begin() + first_row, std::make_move_iterator(summary.begin()), std::make_move_iterator(summary.end()));
  }
}

std::optional<ChangeCount> edit_change_count(const ToolCall& tool) {
  if (tool.kind != "edit" || tool.status != "completed" || !tool.content) return {};
  std::optional<ChangeCount> total;
  for (const auto& item : *tool.content) {
    if (item.type != "diff") continue;
    std::optional<ChangeCount> count;
    if (item.changes) {
      if (item.patch && item.patch->format == "git_patch") {
        count = visit_patch(item.patch->text, [](std::string_view, unsigned, unsigned, std::size_t) {});
      }
    } else if (item.new_text) {
      const std::string_view before = item.old_text ? *item.old_text : std::string_view{};
      if (const auto diff = line_diff(before, *item.new_text)) count = count_diff(*diff);
    }
    if (!count) return {};
    if (!total) total.emplace();
    total->added += count->added;
    total->removed += count->removed;
  }
  return total;
}

void describe_file_changes(std::vector<Row>& rows, const acp_v1::ToolContent& diff, int width) {
  for (const auto& change : *diff.changes) {
    auto label = change.operation;
    if (change.file_type) label += " (" + *change.file_type + ")";
    if (change.old_path) label += "  " + *change.old_path + " →";
    wrap(rows, label + "  " + change.path, width, StyleRole::Warning);
  }
  if (diff.patch && diff.patch->format == "git_patch") describe_patch(rows, diff.patch->text, width);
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
    wrap(rows, "Kind  " + *tool.kind, width, StyleRole::Secondary);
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
    wrap(rows, "Output", width, StyleRole::Secondary, {}, true);
    const auto text = rpc::read<std::string>(tool.raw_output->str);
    wrap(rows, text ? *text : tool.raw_output->str, width);
  }
  if (tool.terminal_output && !tool.terminal_output->empty()) wrap(rows, *tool.terminal_output, width);
  if (tool.content) {
    for (auto next = tool.content->begin(); next != tool.content->end();) {
      const auto& item = *next++;
      if (item.path && !(item.type == "diff" && item.new_text && !item.changes)) {
        wrap(rows, *item.path, width);
      }
      if (item.type == "terminal" && item.terminal_id)
        wrap(rows, "Terminal  " + *item.terminal_id, width, StyleRole::Secondary);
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
        describe_diff(rows, item.path ? *item.path : std::string_view{}, before, *item.new_text, width);
      }
    }
  }
}

void Transcript::add(acp_v1::Event event) {
  const auto& entries = content_.entries();
  const auto previous_size = entries.size();
  const bool user_message =
      std::holds_alternative<Message>(event) && std::get<Message>(event).role == Message::Role::User;
  const bool output_chunk = std::holds_alternative<acp_v1::TerminalOutputChunk>(event) ||
                            std::holds_alternative<acp_v1::ToolContentChunk>(event);
  const auto [index, append, related_activity] = content_.add(std::move(event));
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
  if (last < end) preview.back().text += "…";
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
    const auto prefix = error ? "Error · " : warning ? "Warning · " : "Notice · ";
    const auto role = error ? StyleRole::Error : warning ? StyleRole::Warning : StyleRole::Heading;
    wrap(rows_, prefix + notice->title, width, role, {}, true);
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
      Summary{ToolOutcome::Succeeded, "Succeeded", StyleRole::ActivitySummarySucceeded},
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
      const std::string_view title = tool->title ? *tool->title : std::string_view{};
      const auto verb = tool_verb(*tool, title, false);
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
    std::string_view prefix = expanded ? "▾ " : "▸ ";
    if (!has_summary) wrap(rows_, "Activity", width, StyleRole::Secondary, prefix);
    for (const auto& [outcome, label, role, counts] : summaries) {
      if (counts.empty()) continue;
      std::string text = std::string(label) + " -";
      for (const auto& [verb, count] : counts) {
        text += ' ';
        text += verb;
        text += '(';
        text += std::to_string(count);
        text += ')';
      }
      wrap(rows_, text, width, role, prefix);
      prefix = "  ";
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
      const auto label = tool_heading(std::get<ToolCall>(entries[index]), false);
      rows_.push_back(section_heading("·", label.title, std::move(running->second), width, label.verb));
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
      wrap(rows_, message.text, width, StyleRole::UserMessage, "> ");
      rows_.push_back({.text = {}, .role = StyleRole::UserMessage});
      break;
    case Message::Role::Agent:
    case Message::Role::Thought:
      std::unreachable();
    case Message::Role::System:
      wrap(rows_, message.text, width, StyleRole::Warning, "! ");
      break;
  }
}

void Transcript::render_details(std::size_t index, int width, bool expanded, bool nested) {
  const auto& entry = content_.entries()[index];
  const bool compact = detail_level_ == TranscriptDetailLevel::Compact;
  const bool toggleable = !compact || compact_thought_heading_ == index;
  const std::string_view arrow = toggleable ? (expanded ? "▾" : "▸") : "·";
  const int heading_indent = nested ? std::min(2, std::max(0, width - 4)) : 0;
  width -= heading_indent;
  const int indent = std::min(4, std::max(0, width - 4));
  const int inner_width = width - indent;
  const auto heading = rows_.size();
  if (const auto* group = std::get_if<acp_v1::ThoughtGroup>(&entry)) {
    rows_.push_back(thought_heading(*group, arrow, width, expanded));
    if (expanded) {
      for (const auto& message : group->messages) {
        wrap(rows_, message.text, inner_width, StyleRole::Thinking, inner_width >= 4 ? "• " : "");
      }
    }
  } else if (const auto* tool = std::get_if<ToolCall>(&entry)) {
    const auto counterpart = command_counterpart(tool->source);
    const bool paired = counterpart && content_.tool_index({*counterpart, tool->tool_call_id}).has_value();
    const auto label = tool_heading(*tool, paired);
    const auto changes = edit_change_count(*tool);
    const std::string_view title = changes && label.title.empty() ? "Edited" : std::string_view(label.title);
    rows_.push_back(section_heading(arrow, title, tool_heading_status(*tool), width, label.verb, changes));
    if (expanded) {
      describe_tool(rows_, *tool, inner_width);
      const auto body = heading + 1;
      const auto count = rows_.size() - body;
      if (count > INLINE_TOOL_LINES) {
        const auto omitted = count - INLINE_TOOL_LINES + 1;
        rows_.erase(rows_.begin() + body, rows_.begin() + body + omitted - 1);
        rows_[body] = {fit_head("… " + std::to_string(omitted) + " earlier lines · M-x tools", inner_width),
                       StyleRole::Secondary};
      }
    }
  } else {
    const auto& compaction = std::get<acp_v1::Compaction>(entry);
    rows_.push_back(section_heading(arrow, "Context compaction", section_status(compaction.status), width));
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
