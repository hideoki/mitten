#pragma once

#include <map>

#include "acp_types.hpp"

namespace mitten::acp_v1 {

struct ThoughtGroup {
  std::vector<Message> messages;
};

struct InteractionEntry {
  InteractionStarted request;
  std::optional<InteractionResolved> response{};
};

class TranscriptContent {
public:
  using Entry = std::variant<Message, ThoughtGroup, ToolCall, Notice, Compaction, InteractionEntry>;

  struct Change {
    std::size_t entry;
    std::optional<std::size_t> append_offset{};
    std::optional<std::size_t> related_activity{};
  };

  Change add(Event event);
  const std::vector<Entry>& entries() const { return entries_; }
  const std::vector<std::size_t>& detail_entries() const { return detail_entries_; }
  std::vector<ActivityId> tools() const;
  std::optional<std::size_t> tool_index(const ActivityId& id) const;
  const ToolCall* tool(const ActivityId& id) const;
  std::optional<std::size_t> terminal_owner(std::string_view id) const;

private:
  Change add_entry(Entry entry);
  Change add_message(Message message);
  Change add_thought(Message message);
  Change append_message(std::size_t index, const std::string& suffix);
  std::optional<std::size_t> update_terminal_references(std::size_t tool, const ToolCall* previous,
                                                        const ToolCall& next);
  std::optional<std::size_t> adjust_terminal_references(std::string_view id, std::size_t tool, int delta);

  struct ThoughtPosition {
    std::size_t entry;
    std::size_t message;
  };

  std::vector<Entry> entries_;
  std::map<ActivityId, std::size_t> tools_;
  std::map<std::string, std::map<std::size_t, int>, std::less<>> terminal_references_;
  std::map<std::string, std::size_t, std::less<>> compactions_;
  std::map<std::pair<Message::Role, std::string>, std::size_t> messages_;
  std::map<std::string, ThoughtPosition, std::less<>> thoughts_;
  std::map<InteractionId, std::size_t> interactions_;
  std::vector<std::size_t> detail_entries_;
};

}  // namespace mitten::acp_v1
