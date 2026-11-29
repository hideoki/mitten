#include "transcript_content.hpp"

#include <algorithm>

namespace mitten::acp_v1 {
namespace {

void keep_terminal_tail(std::string& text) {
  constexpr auto MAX_OUTPUT = 256 * 1024;
  if (text.size() <= MAX_OUTPUT) return;
  auto start = text.size() - MAX_OUTPUT;
  while (start < text.size() && (static_cast<unsigned char>(text[start]) & 0xc0) == 0x80) ++start;
  text.erase(0, start);
}

}  // namespace

TranscriptContent::Change TranscriptContent::add(acp_v1::Event event) {
  if (auto* request = std::get_if<InteractionStarted>(&event)) {
    const auto [entry, inserted] = interactions_.try_emplace(request->id, entries_.size());
    if (inserted) return add_entry(InteractionEntry{std::move(*request)});
    return {entry->second};
  }
  if (auto* response = std::get_if<InteractionResolved>(&event)) {
    const auto entry = interactions_.find(response->id);
    if (entry == interactions_.end()) return {entries_.size()};
    std::get<InteractionEntry>(entries_[entry->second]).response = std::move(*response);
    return {entry->second};
  }
  if (auto* message = std::get_if<Message>(&event)) {
    if (message->role == Message::Role::Thought) {
      return add_thought(std::move(*message));
    }
    return add_message(std::move(*message));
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
    return {entry->second};
  }
  if (auto* chunk = std::get_if<acp_v1::ToolContentChunk>(&event)) {
    const auto [entry, inserted] =
        tools_.try_emplace(acp_v1::ActivityId{ActivityKind::Tool, chunk->tool_call_id}, entries_.size());
    if (inserted) add_entry(ToolCall{.tool_call_id = chunk->tool_call_id, .join_content_text = true});
    auto& tool = std::get<ToolCall>(entries_[entry->second]);
    if (!tool.content) tool.content.emplace();
    const auto terminal = chunk->content.terminal_reference();
    const auto related = terminal ? adjust_terminal_references(*terminal, entry->second, 1) : std::nullopt;
    tool.content->push_back(std::move(chunk->content));
    return {.entry = entry->second, .related_activity = related};
  }
  if (auto* update = std::get_if<acp_v1::Compaction>(&event)) {
    const auto [entry, inserted] = compactions_.try_emplace(update->compaction_id, entries_.size());
    if (inserted) {
      add_entry(acp_v1::Compaction{update->compaction_id, "in_progress", {}, {}});
    }
    std::get<acp_v1::Compaction>(entries_[entry->second]).apply(std::move(*update));
    return {entry->second};
  }
  if (auto* tool = std::get_if<ToolCall>(&event)) {
    if (tool->terminal_output) keep_terminal_tail(*tool->terminal_output);
    const auto [entry, inserted] = tools_.try_emplace(tool->activity_id(), entries_.size());
    auto* previous = inserted ? nullptr : &std::get<ToolCall>(entries_[entry->second]);
    const auto related = tool->source == ActivityKind::Terminal
                             ? terminal_owner(tool->tool_call_id)
                             : update_terminal_references(entry->second, previous, *tool);
    if (!inserted) {
      if (tool->source == ActivityKind::Terminal && !tool->terminal_output) {
        tool->terminal_output = std::move(previous->terminal_output);
      }
      *previous = std::move(*tool);
    } else {
      add_entry(std::move(*tool));
    }
    return {.entry = entry->second, .related_activity = related};
  }
  return add_entry(std::move(std::get<acp_v1::Notice>(event)));
}

std::optional<std::size_t> TranscriptContent::update_terminal_references(std::size_t tool, const ToolCall* previous,
                                                                         const ToolCall& next) {
  if (next.source != ActivityKind::Tool) return std::nullopt;
  std::map<std::string_view, int> changes;
  const auto collect = [&](const ToolCall& tool, int delta) {
    if (!tool.content) return;
    for (const auto& item : *tool.content) {
      if (const auto id = item.terminal_reference()) changes[*id] += delta;
    }
  };
  if (previous) collect(*previous, -1);
  collect(next, 1);
  std::optional<std::size_t> earliest;
  for (const auto& [id, delta] : changes) {
    if (delta == 0) continue;
    if (const auto index = adjust_terminal_references(id, tool, delta); index && (!earliest || *index < *earliest)) {
      earliest = index;
    }
  }
  return earliest;
}

std::optional<std::size_t> TranscriptContent::adjust_terminal_references(std::string_view id, std::size_t tool,
                                                                         int delta) {
  const auto before = terminal_owner(id);
  const auto entry = terminal_references_.try_emplace(std::string(id)).first;
  auto& references = entry->second;
  const auto count = references.try_emplace(tool, 0).first;
  count->second += delta;
  if (count->second == 0) references.erase(count);
  if (references.empty()) terminal_references_.erase(entry);
  const auto after = terminal_owner(id);
  if (before == after) return std::nullopt;
  // A reference change can move a terminal's outcome between activity groups.
  const auto index = tool_index({ActivityKind::Terminal, std::string(id)});
  if (!index) return std::nullopt;
  return std::min({*index, before.value_or(*index), after.value_or(*index)});
}

TranscriptContent::Change TranscriptContent::add_entry(Entry entry) {
  if (!std::holds_alternative<Message>(entry) && !std::holds_alternative<acp_v1::Notice>(entry)) {
    detail_entries_.push_back(entries_.size());
  }
  entries_.push_back(std::move(entry));
  return {entries_.size() - 1};
}

TranscriptContent::Change TranscriptContent::add_message(Message message) {
  if (message.upsert && message.id) {
    const auto [entry, inserted] = messages_.try_emplace(std::pair{message.role, *message.id}, entries_.size());
    if (!inserted) {
      if (message.append) {
        return append_message(entry->second, message.text);
      }
      std::get<Message>(entries_[entry->second]).text = std::move(message.text);
      return {entry->second};
    }
  } else if (message.append && !entries_.empty()) {
    const auto* previous = std::get_if<Message>(&entries_.back());
    if (previous && previous->role == message.role && previous->id == message.id) {
      return append_message(entries_.size() - 1, message.text);
    }
  }
  return add_entry(std::move(message));
}

TranscriptContent::Change TranscriptContent::add_thought(Message message) {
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
      return {group_index};
    }
  } else if (group && message.append && group->messages.back().id == message.id) {
    group->messages.back().text += message.text;
    return {index};
  }
  if (group) {
    group->messages.push_back(std::move(message));
    return {index};
  }
  ThoughtGroup first;
  first.messages.push_back(std::move(message));
  return add_entry(std::move(first));
}

TranscriptContent::Change TranscriptContent::append_message(std::size_t index, const std::string& suffix) {
  auto& text = std::get<Message>(entries_[index]).text;
  const auto start = text.size();
  text += suffix;
  return {index, start};
}

std::vector<acp_v1::ActivityId> TranscriptContent::tools() const {
  std::vector<acp_v1::ActivityId> result;
  for (const auto& event : entries_) {
    if (const auto* tool = std::get_if<ToolCall>(&event)) result.push_back(tool->activity_id());
  }
  return result;
}

std::optional<std::size_t> TranscriptContent::tool_index(const ActivityId& id) const {
  const auto entry = tools_.find(id);
  if (entry == tools_.end()) return std::nullopt;
  return entry->second;
}

const ToolCall* TranscriptContent::tool(const ActivityId& id) const {
  const auto index = tool_index(id);
  return index ? &std::get<ToolCall>(entries_[*index]) : nullptr;
}

std::optional<std::size_t> TranscriptContent::terminal_owner(std::string_view id) const {
  const auto found = terminal_references_.find(id);
  if (found == terminal_references_.end()) return std::nullopt;
  return found->second.begin()->first;
}

}  // namespace mitten::acp_v1
