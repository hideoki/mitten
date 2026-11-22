#include "tui_transcript.hpp"

#include <algorithm>
#include <ftxui/screen/string.hpp>
#include <iterator>
#include <utility>

#include "line_diff.hpp"

namespace mitten::tui {

using namespace ftxui;

using acp_v1::ActivityKind;
using acp_v1::Message;
using acp_v1::ToolCall;

namespace {

constexpr std::string_view REPLY_PREFIX = "* ";

bool has_details(const acp_v1::Event& event) {
  if (const auto* message = std::get_if<Message>(&event)) {
    return message->role == Message::Role::Thought && !message->text.empty();
  }
  if (const auto* tool = std::get_if<ToolCall>(&event)) {
    return tool->kind || tool->raw_input || tool->raw_output || (tool->locations && !tool->locations->empty()) ||
           (tool->content && !tool->content->empty()) || (tool->terminal_output && !tool->terminal_output->empty());
  }
  if (const auto* compaction = std::get_if<acp_v1::Compaction>(&event)) {
    return compaction->summary && !compaction->summary->empty();
  }
  return false;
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
  if (auto* chunk = std::get_if<acp_v1::TerminalOutputChunk>(&event)) {
    const auto [entry, inserted] =
        tools_.try_emplace(acp_v1::ActivityId{ActivityKind::Terminal, chunk->terminal_id}, entries_.size());
    if (inserted) {
      entries_.emplace_back(ToolCall{.tool_call_id = std::move(chunk->terminal_id), .source = ActivityKind::Terminal});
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
    if (inserted) entries_.emplace_back(ToolCall{.tool_call_id = chunk->tool_call_id, .join_content_text = true});
    auto& tool = std::get<ToolCall>(entries_[entry->second]);
    if (!tool.content) tool.content.emplace();
    tool.content->push_back(std::move(chunk->content));
    invalidate(entry->second);
    return;
  }
  if (auto* message = std::get_if<Message>(&event); message && message->upsert && message->id) {
    const auto [entry, inserted] = messages_.try_emplace(std::pair{message->role, *message->id}, entries_.size());
    if (!inserted) {
      auto& previous = std::get<Message>(entries_[entry->second]);
      if (message->append) {
        append_message(entry->second, message->text);
      } else {
        previous.text = std::move(message->text);
        invalidate(entry->second);
      }
      return;
    }
    entries_.push_back(std::move(event));
    return;
  }
  if (auto* update = std::get_if<acp_v1::Compaction>(&event)) {
    const auto [entry, inserted] = compactions_.try_emplace(update->compaction_id, entries_.size());
    if (inserted) {
      entries_.emplace_back(acp_v1::Compaction{update->compaction_id, "in_progress", {}, {}});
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
      entries_[entry->second] = std::move(event);
      invalidate(entry->second);
      return;
    }
  } else if (const auto* message = std::get_if<Message>(&event); message && message->append && !entries_.empty()) {
    auto* previous = std::get_if<Message>(&entries_.back());
    if (previous && previous->role == message->role && previous->id == message->id) {
      append_message(entries_.size() - 1, message->text);
      return;
    }
  }
  entries_.push_back(std::move(event));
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
  const int bottom = last_page(rows_.size(), height_);
  const int next = std::clamp(top_.value_or(bottom) + lines, 0, bottom);
  top_ = next < bottom ? std::optional{next} : std::nullopt;
}

void Transcript::follow() {
  top_.reset();
  scroll_anchor_.reset();
}
bool Transcript::following() const { return !top_; }

bool Transcript::toggle_visible_details() {
  if (visible_details_.empty()) return false;
  toggle_details(visible_details_.back());
  return true;
}

bool Transcript::toggle_details_at(int x, int y) {
  if (!box_.Contain(x, y)) return false;
  const auto heading = std::ranges::find(visible_details_, y - box_.y_min, &DetailsHeading::row);
  if (heading == visible_details_.end() || x - box_.x_min >= heading->width) return false;
  toggle_details(*heading);
  return true;
}

void Transcript::toggle_details(DetailsHeading heading) {
  if (expanded_.erase(heading.entry) == 0) expanded_.insert(heading.entry);
  scroll_anchor_ = heading;
  invalidate(heading.entry);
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
  const auto top = static_cast<std::size_t>(top_.value_or(last_page(rows_.size(), height_)));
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

Element Transcript::render(int width, int height) {
  height_ = height;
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
    const bool expanded = expanded_.contains(index);
    const auto arrow = has_details(entries_[index]) ? (expanded ? "▾ " : "▸ ") : "";
    if (const auto* message = std::get_if<Message>(&entries_[index])) {
      render_message(*message, width, arrow, expanded);
    } else if (const auto* tool = std::get_if<ToolCall>(&entries_[index])) {
      const auto label = std::string(activity_label(tool->source));
      wrap(rows_, label + " · " + activity_status(*tool) + " · " + tool->title.value_or(tool->tool_call_id), width,
           ATTENTION, true, arrow);
      if (expanded) describe_tool(rows_, *tool, width);
    } else if (const auto* notice = std::get_if<acp_v1::Notice>(&entries_[index])) {
      const bool error = notice->severity == "error";
      const bool warning = notice->severity == "warning";
      const auto prefix = error ? "Error · " : warning ? "Warning · " : "Notice · ";
      wrap(rows_, prefix + notice->title, width, error ? Color::RedLight : warning ? ATTENTION : ACCENT, true);
      if (notice->description) wrap(rows_, *notice->description, width);
    } else {
      const auto& compaction = std::get<acp_v1::Compaction>(entries_[index]);
      auto status = compaction.status == "in_progress" ? "in progress" : compaction.status;
      wrap(rows_, "Context compaction · " + status, width, MUTED, true, arrow);
      if (expanded && compaction.summary) {
        for (const auto& block : *compaction.summary) wrap(rows_, block, width);
      }
      if (compaction.error && !compaction.error->empty()) wrap(rows_, *compaction.error, width, ATTENTION);
    }
  }

  if (const auto anchor = std::exchange(scroll_anchor_, std::nullopt)) {
    const int last_heading_row = height - (expanded_.contains(anchor->entry) ? 2 : 1);
    const int row = std::clamp(anchor->row, 0, std::max(0, last_heading_row));
    top_ = std::max(0, static_cast<int>(heading_row(anchor->entry)) - row);
  }
  const int bottom = last_page(rows_.size(), height);
  if (top_ && *top_ >= bottom) {
    follow();
  }
  const int top = top_.value_or(bottom);
  visible_details_.clear();
  const auto after_top = std::ranges::upper_bound(row_offsets_, static_cast<std::size_t>(top));
  const auto first = after_top == row_offsets_.begin() ? after_top : std::prev(after_top);
  for (auto offset = first; offset != row_offsets_.end(); ++offset) {
    const auto entry = static_cast<std::size_t>(offset - row_offsets_.begin());
    const auto heading = heading_row(entry);
    const int row = static_cast<int>(heading) - top;
    if (row >= height) break;
    if (has_details(entries_[entry])) visible_details_.push_back({entry, row, string_width(rows_[heading].text)});
  }
  return render_rows(rows_, top, height) | reflect(box_);
}

std::size_t Transcript::heading_row(std::size_t index) const { return row_offsets_[index] + (index != 0); }

void Transcript::invalidate(std::size_t index) {
  if (pending_append_ && pending_append_->entry >= index) pending_append_.reset();
  if (index < row_offsets_.size()) {
    rows_.resize(row_offsets_[index]);
    row_offsets_.resize(index);
  }
}

void Transcript::render_message(const Message& message, int width, std::string_view arrow, bool expanded) {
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
      wrap(rows_, "Thinking", width, MUTED, true, arrow);
      if (!expanded) return;
      color = MUTED;
      break;
    case Message::Role::System:
      prefix = "! ";
      color = ATTENTION;
      break;
  }
  wrap(rows_, message.text, width, color, false, prefix);
}

}  // namespace mitten::tui
