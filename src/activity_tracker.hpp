#pragma once

#include <map>
#include <set>

#include "acp_patch.hpp"
#include "acp_types.hpp"
#include "terminal_text_filter.hpp"

namespace mitten::acp {

struct ActivityUpdate {
  Patch<std::string> title{};
  Patch<std::string> kind{};
  Patch<std::string> status{};
  Patch<std::vector<Location>> locations{};
  Patch<std::vector<ToolContent>> content{};
  Patch<rpc::Raw> raw_input{};
  Patch<rpc::Raw> raw_output{};
  std::optional<bool> cancellable{};
};

class ActivityTracker {
public:
  const ToolCall& merge(const ActivityId& id, ActivityUpdate update);
  ToolCall merge_terminal(std::string_view id, ActivityUpdate update, const std::optional<std::string>& output);
  const ToolCall* find(const ActivityId& id) const;
  void append_tool_content(std::string_view id, const ToolContent& content);
  std::string append_terminal_output(std::string_view id, std::string_view bytes);
  const ToolCall* update_subagent_state(std::string_view id, std::string status);

  std::set<ActivityId> cancellable_activities() const;
  bool can_cancel(const ActivityId& id) const;
  bool has_pending_cancellations() const { return !pending_cancellations_.empty(); }
  void track_cancellation(rpc::Id request, const ActivityId& id);
  bool finish_cancellation(const rpc::Id& request);
  void clear_pending_cancellations();
  void clear();

private:
  struct Activity {
    ToolCall tool;
    bool cancellable = false;
    TerminalTextFilter terminal_filter;
  };

  Activity& get_or_create(const ActivityId& id);
  Activity& apply_update(const ActivityId& id, ActivityUpdate& update);
  void update_cancel_candidates(const ActivityId& id, const Activity& activity);

  std::map<ActivityId, Activity> activities_;
  std::set<ActivityId> cancel_candidates_;
  std::map<rpc::Id, ActivityId> pending_cancellations_;
};

}  // namespace mitten::acp
