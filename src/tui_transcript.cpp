#include "tui_transcript.hpp"

#include <algorithm>
#include <utility>

#include "line_diff.hpp"

namespace mitten::tui {

using namespace ftxui;

using acp_v1::Message;
using acp_v1::ToolCall;

namespace {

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

}  // namespace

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
  if (tool.content) {
    for (const auto& item : *tool.content) {
      if (item.path) {
        wrap(rows, *item.path, width);
      }
      if (item.content && item.content->text) {
        wrap(rows, *item.content->text, width);
      }
      if (item.type == "diff" && item.new_text) {
        const std::string_view before = item.old_text ? *item.old_text : std::string_view{};
        describe_diff(rows, before, *item.new_text, width);
      }
    }
  }
}

void Transcript::add(acp_v1::Event event) {
  if (auto* message = std::get_if<Message>(&event); message && message->upsert && message->id) {
    const auto [entry, inserted] = messages_.try_emplace(std::pair{message->role, *message->id}, entries_.size());
    if (!inserted) {
      auto& previous = std::get<Message>(entries_[entry->second]);
      if (message->append) {
        previous.text += message->text;
      } else {
        previous.text = std::move(message->text);
      }
      invalidate(entry->second);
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
    const auto [entry, inserted] = tools_.try_emplace(tool->tool_call_id, entries_.size());
    if (!inserted) {
      entries_[entry->second] = std::move(event);
      invalidate(entry->second);
      return;
    }
  } else if (const auto* message = std::get_if<Message>(&event); message && message->append && !entries_.empty()) {
    auto* previous = std::get_if<Message>(&entries_.back());
    if (previous && previous->role == message->role && previous->id == message->id) {
      previous->text += message->text;
      invalidate(entries_.size() - 1);
      return;
    }
  }
  entries_.push_back(std::move(event));
}

void Transcript::scroll(int lines) {
  const int bottom = last_page(rows_.size(), height_);
  const int next = std::clamp(top_.value_or(bottom) + lines, 0, bottom);
  top_ = next < bottom ? std::optional{next} : std::nullopt;
}

void Transcript::first_page() {
  if (last_page(rows_.size(), height_) > 0) top_ = 0;
}

void Transcript::follow() { top_.reset(); }
bool Transcript::following() const { return !top_; }

std::vector<const ToolCall*> Transcript::tools() const {
  std::vector<const ToolCall*> result;
  for (const auto& event : entries_) {
    if (const auto* tool = std::get_if<ToolCall>(&event)) result.push_back(tool);
  }
  return result;
}

Element Transcript::render(int width, int height) {
  height_ = height;
  if (width != width_) {
    width_ = width;
    invalidate(0);
  }
  for (auto index = row_offsets_.size(); index < entries_.size(); ++index) {
    row_offsets_.push_back(rows_.size());
    if (index != 0) {
      rows_.push_back({});
    }
    if (const auto* message = std::get_if<Message>(&entries_[index])) {
      render_message(*message, width);
    } else if (const auto* tool = std::get_if<ToolCall>(&entries_[index])) {
      const auto status = tool->status.value_or("pending");
      wrap(rows_, "Tool · " + status + " · " + tool->title.value_or(tool->tool_call_id), width, ATTENTION, true);
    } else if (const auto* notice = std::get_if<acp_v1::Notice>(&entries_[index])) {
      const bool error = notice->severity == "error";
      const bool warning = notice->severity == "warning";
      const auto prefix = error ? "Error · " : warning ? "Warning · " : "Notice · ";
      wrap(rows_, prefix + notice->title, width, error ? Color::RedLight : warning ? ATTENTION : ACCENT, true);
      if (notice->description) wrap(rows_, *notice->description, width);
    } else {
      const auto& compaction = std::get<acp_v1::Compaction>(entries_[index]);
      auto status = compaction.status == "in_progress" ? "in progress" : compaction.status;
      wrap(rows_, "Context compaction · " + status, width, MUTED, true);
      if (compaction.summary) {
        for (const auto& block : *compaction.summary) wrap(rows_, block, width);
      }
      if (compaction.error && !compaction.error->empty()) wrap(rows_, *compaction.error, width, ATTENTION);
    }
  }

  const int bottom = last_page(rows_.size(), height);
  if (top_ && *top_ >= bottom) {
    follow();
  }
  return render_rows(rows_, top_.value_or(bottom), height);
}

void Transcript::invalidate(std::size_t index) {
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
      prefix = "* ";
      break;
    case Message::Role::Thought:
      wrap(rows_, "Thinking", width, MUTED, true);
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
