#include "tui_transcript.hpp"

#include <algorithm>
#include <charconv>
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

constexpr std::string_view REPLY_PREFIX = "* ";
constexpr std::size_t INLINE_TOOL_LINES = 12;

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

std::string tool_heading_title(const ToolCall& tool) {
  if (tool.kind == "execute" && tool.raw_input) {
    if (const auto input = rpc::read<tool_detail::Input>(tool.raw_input->str)) {
      if (input->command && !input->command->empty()) return *input->command;
      if (input->cmd && !input->cmd->empty()) return *input->cmd;
    }
  }
  if (tool.title && !tool.title->empty()) return *tool.title;
  return std::string(activity_label(tool.source)) + " " + tool.tool_call_id;
}

Row section_heading(std::string_view arrow, std::string_view title, HeadingStatus status, int width) {
  if (width <= 2) return {std::string(arrow), status.color, true};
  const auto prefix = std::string(arrow) + " ";
  const int available = width - 2;
  if (available < 5) {
    return {prefix + fit_head(std::move(status.text), available), status.color, true};
  }
  const auto label = fit_head(std::move(status.text), available - 4);
  const int title_width = available - 2 - string_width(label);
  return {prefix + fit_head(display_text(title, false), title_width) + "  " + label, status.color, true};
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

void keep_terminal_tail(std::string& text) {
  constexpr auto MAX_OUTPUT = 256 * 1024;
  if (text.size() <= MAX_OUTPUT) return;
  auto start = text.size() - MAX_OUTPUT;
  while (start < text.size() && is_utf8_continuation(text[start])) ++start;
  text.erase(0, start);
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
  if (auto* message = std::get_if<Message>(&event)) {
    if (message->role == Message::Role::Thought) {
      add_thought(std::move(*message));
    } else {
      add_message(std::move(*message));
    }
    return;
  }
  if (auto* chunk = std::get_if<acp_v1::TerminalOutputChunk>(&event)) {
    const auto [entry, inserted] =
        tools_.try_emplace(acp_v1::ActivityId{ActivityKind::Terminal, chunk->terminal_id}, entries_.size());
    if (inserted) {
      add_entry(ToolCall{.tool_call_id = std::move(chunk->terminal_id), .source = ActivityKind::Terminal});
    }
    auto& output = std::get<ToolCall>(entries_[entry->second]).terminal_output;
    if (!output) output.emplace();
    *output += chunk->text;
    keep_terminal_tail(*output);
    invalidate(entry->second);
    return;
  }
  if (auto* chunk = std::get_if<acp_v1::ToolContentChunk>(&event)) {
    const auto [entry, inserted] =
        tools_.try_emplace(acp_v1::ActivityId{ActivityKind::Tool, chunk->tool_call_id}, entries_.size());
    if (inserted) add_entry(ToolCall{.tool_call_id = chunk->tool_call_id, .join_content_text = true});
    auto& tool = std::get<ToolCall>(entries_[entry->second]);
    if (!tool.content) tool.content.emplace();
    tool.content->push_back(std::move(chunk->content));
    invalidate(entry->second);
    return;
  }
  if (auto* update = std::get_if<acp_v1::Compaction>(&event)) {
    const auto [entry, inserted] = compactions_.try_emplace(update->compaction_id, entries_.size());
    if (inserted) {
      add_entry(acp_v1::Compaction{update->compaction_id, "in_progress", {}, {}});
    }
    std::get<acp_v1::Compaction>(entries_[entry->second]).apply(std::move(*update));
    invalidate(entry->second);
    return;
  }
  if (auto* tool = std::get_if<ToolCall>(&event)) {
    if (tool->terminal_output) keep_terminal_tail(*tool->terminal_output);
    const auto [entry, inserted] = tools_.try_emplace(tool->activity_id(), entries_.size());
    if (!inserted) {
      if (tool->source == ActivityKind::Terminal && !tool->terminal_output) {
        tool->terminal_output = std::move(std::get<ToolCall>(entries_[entry->second]).terminal_output);
      }
      entries_[entry->second] = std::move(*tool);
      invalidate(entry->second);
    } else {
      add_entry(std::move(*tool));
    }
  } else {
    add_entry(std::move(std::get<acp_v1::Notice>(event)));
  }
}

void Transcript::add_entry(Entry entry) {
  if (!std::holds_alternative<Message>(entry) && !std::holds_alternative<acp_v1::Notice>(entry)) {
    detail_entries_.push_back(entries_.size());
  }
  entries_.push_back(std::move(entry));
}

void Transcript::add_message(Message message) {
  if (message.upsert && message.id) {
    const auto [entry, inserted] = messages_.try_emplace(std::pair{message.role, *message.id}, entries_.size());
    if (!inserted) {
      if (message.append) {
        append_message(entry->second, message.text);
      } else {
        std::get<Message>(entries_[entry->second]).text = std::move(message.text);
        invalidate(entry->second);
      }
      return;
    }
  } else if (message.append && !entries_.empty()) {
    const auto* previous = std::get_if<Message>(&entries_.back());
    if (previous && previous->role == message.role && previous->id == message.id) {
      append_message(entries_.size() - 1, message.text);
      return;
    }
  }
  if (message.role == Message::Role::User) latest_prompt_ = entries_.size();
  add_entry(std::move(message));
}

void Transcript::add_thought(Message message) {
  auto* group = entries_.empty() ? nullptr : std::get_if<ThoughtGroup>(&entries_.back());
  const auto index = group ? entries_.size() - 1 : entries_.size();
  if (message.upsert && message.id) {
    const auto [entry, inserted] =
        thoughts_.try_emplace(*message.id, ThoughtPosition{index, group ? group->messages.size() : 0});
    if (!inserted) {
      const auto [group_index, message_index] = entry->second;
      auto& text = std::get<ThoughtGroup>(entries_[group_index]).messages[message_index].text;
      if (message.append) {
        text += message.text;
      } else {
        text = std::move(message.text);
      }
      invalidate(group_index);
      return;
    }
  } else if (group && message.append && group->messages.back().id == message.id) {
    group->messages.back().text += message.text;
    invalidate(index);
    return;
  }
  if (group) {
    group->messages.push_back(std::move(message));
    invalidate(index);
  } else {
    ThoughtGroup first;
    first.messages.push_back(std::move(message));
    add_entry(std::move(first));
  }
}

void Transcript::append_message(std::size_t index, const std::string& suffix) {
  if (suffix.empty()) return;
  auto& message = std::get<Message>(entries_[index]);
  if (index < row_offsets_.size() && (!pending_append_ || pending_append_->entry != index)) {
    const auto end = index + 1 < row_offsets_.size() ? row_offsets_[index + 1] : rows_.size();
    if (message.role == Message::Role::Agent && end > heading_row(index)) {
      rows_.resize(end);
      row_offsets_.resize(index + 1);
      pending_append_ = PendingAppend{index, message.text.size()};
    } else {
      invalidate(index);
    }
  }
  message.text += suffix;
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

bool Transcript::select_details() {
  if (detail_entries_.empty()) return false;
  if (selected_details_) return true;
  if (visible_details_.empty()) {
    const auto next = std::ranges::upper_bound(detail_entries_, viewport_entry_);
    selected_details_ = next == detail_entries_.begin() ? *next : *std::prev(next);
  } else {
    selected_details_ = visible_details_.back().entry;
  }
  top_ = rendered_top_;
  return true;
}

void Transcript::move_details(int direction) {
  if (!selected_details_) return;
  const auto current = std::ranges::lower_bound(detail_entries_, *selected_details_);
  const auto offset =
      std::clamp(current - detail_entries_.begin() + direction, std::ptrdiff_t{0}, std::ssize(detail_entries_) - 1);
  const auto target = detail_entries_[offset];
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

std::vector<acp_v1::ActivityId> Transcript::tools() const {
  std::vector<acp_v1::ActivityId> result;
  for (const auto& event : entries_) {
    if (const auto* tool = std::get_if<ToolCall>(&event)) result.push_back(tool->activity_id());
  }
  return result;
}

const ToolCall* Transcript::tool(const acp_v1::ActivityId& id) const {
  const auto entry = tools_.find(id);
  return entry == tools_.end() ? nullptr : &std::get<ToolCall>(entries_[entry->second]);
}

TranscriptLinks Transcript::file_links() const {
  TranscriptLinks result;
  const auto is_reply = [](const auto& event) {
    const auto* message = std::get_if<Message>(&event);
    return message && message->role == Message::Role::Agent;
  };
  const auto top = static_cast<std::size_t>(rendered_top_);
  const auto viewport_end = top + height_;
  std::size_t reply = entries_.size();
  auto end = rows_.size();
  for (auto index = row_offsets_.size(); index > 0 && end > top; --index) {
    const auto start = heading_row(index - 1);
    if (start < viewport_end && is_reply(entries_[index - 1])) {
      reply = index - 1;
      break;
    }
    end = row_offsets_[index - 1];
  }
  if (reply == entries_.size()) {
    const auto latest = std::find_if(entries_.rbegin(), entries_.rend(), is_reply);
    if (latest != entries_.rend()) reply = static_cast<std::size_t>(latest.base() - entries_.begin() - 1);
  }

  for (std::size_t index = 0; index < entries_.size(); ++index) {
    const auto* message = std::get_if<Message>(&entries_[index]);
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
  if (!latest_prompt_ || height < 2) return {};
  const auto index = *latest_prompt_;
  const auto first = heading_row(index);
  const auto end = index + 1 < row_offsets_.size() ? row_offsets_[index + 1] : rows_.size();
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
  if (const auto append = std::exchange(pending_append_, std::nullopt)) {
    const auto& message = std::get<Message>(entries_[append->entry]);
    const auto suffix = std::string_view(message.text).substr(append->offset);
    if (!append_wrapped(rows_, heading_row(append->entry), suffix, width, REPLY_PREFIX)) invalidate(append->entry);
  }
  for (auto index = row_offsets_.size(); index < entries_.size(); ++index) {
    row_offsets_.push_back(rows_.size());
    if (index != 0) {
      rows_.push_back({});
    }
    if (const auto* message = std::get_if<Message>(&entries_[index])) {
      render_message(*message, width);
    } else if (const auto* notice = std::get_if<acp_v1::Notice>(&entries_[index])) {
      const bool error = notice->severity == "error";
      const bool warning = notice->severity == "warning";
      const auto prefix = error ? "Error · " : warning ? "Warning · " : "Notice · ";
      wrap(rows_, prefix + notice->title, width, error ? Color::RedLight : warning ? ATTENTION : ACCENT, true);
      if (notice->description) wrap(rows_, *notice->description, width);
    } else {
      render_details(index, width);
    }
  }

  const int highlighted = selected_details_ ? static_cast<int>(heading_row(*selected_details_)) : -1;
  const auto view_top = [&](int preview_height) {
    const int body_height = height - preview_height;
    const int bottom = last_page(rows_.size(), body_height);
    int top = std::min(top_.value_or(bottom), bottom);
    if (scroll_anchor_) {
      const auto [entry, row, _] = *scroll_anchor_;
      const int last_heading_row = body_height - (expanded_.contains(entry) ? 2 : 1);
      const int anchor_row = std::clamp(row - preview_height, 0, std::max(0, last_heading_row));
      // Allow empty space below the end so collapsing a section can keep its heading in place.
      top = std::max(0, static_cast<int>(heading_row(entry)) - anchor_row);
    }
    if (selected_details_) top = std::clamp(top, std::max(0, highlighted - body_height + 1), highlighted);
    return top;
  };

  // Decide whether to pin the prompt before reserving space for its preview.
  const int unpinned_top = view_top(0);
  const auto preview = working ? prompt_preview(width, height, unpinned_top) : std::vector<Row>{};
  const int preview_height = static_cast<int>(preview.size());
  height_ = height - preview_height;
  rendered_bottom_ = last_page(rows_.size(), height_);
  const int top = preview_height ? view_top(preview_height) : unpinned_top;
  top_ = selected_details_ || scroll_anchor_ || top != rendered_bottom_ ? std::optional{top} : std::nullopt;
  rendered_top_ = top;

  visible_details_.clear();
  const auto after_top = std::ranges::upper_bound(row_offsets_, static_cast<std::size_t>(top));
  const auto first = after_top == row_offsets_.begin() ? after_top : std::prev(after_top);
  viewport_entry_ = static_cast<std::size_t>(first - row_offsets_.begin());
  auto entry = std::ranges::lower_bound(detail_entries_, viewport_entry_);
  for (; entry != detail_entries_.end(); ++entry) {
    const auto heading = heading_row(*entry);
    const int row = static_cast<int>(heading) - top;
    if (row >= height_) break;
    if (row >= 0) visible_details_.push_back({*entry, row + preview_height, string_width(rows_[heading].text)});
  }
  auto body = render_rows(rows_, top, height_, highlighted, highlighted + 1);
  if (preview_height) {
    return vbox({render_rows(preview, 0, preview_height), std::move(body)}) | reflect(box_);
  }
  return body | reflect(box_);
}

std::size_t Transcript::heading_row(std::size_t index) const { return row_offsets_[index] + (index != 0); }

void Transcript::invalidate(std::size_t index) {
  if (pending_append_ && pending_append_->entry >= index) pending_append_.reset();
  if (index < row_offsets_.size()) {
    rows_.resize(row_offsets_[index]);
    row_offsets_.resize(index);
  }
}

void Transcript::render_message(const Message& message, int width) {
  std::string_view prefix;
  Color color = Color::Default;
  switch (message.role) {
    case Message::Role::User:
      prefix = "> ";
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
  wrap(rows_, message.text, width, color, false, prefix);
}

void Transcript::render_details(std::size_t index, int width) {
  const bool expanded = expanded_.contains(index);
  const std::string_view arrow = expanded ? "▾" : "▸";
  const int indent = std::min(4, std::max(0, width - 4));
  const int inner_width = width - indent;
  const auto heading = rows_.size();
  if (const auto* group = std::get_if<ThoughtGroup>(&entries_[index])) {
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
  } else if (const auto* tool = std::get_if<ToolCall>(&entries_[index])) {
    rows_.push_back(section_heading(arrow, tool_heading_title(*tool), tool_heading_status(*tool), width));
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
    const auto& compaction = std::get<acp_v1::Compaction>(entries_[index]);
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
