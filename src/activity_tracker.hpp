#pragma once

#include <map>
#include <set>

#include "acp_types.hpp"

namespace mitten::acp_v1 {

// An absent patch leaves the field alone. A present patch may clear it.
template <class T>
using ActivityField = std::optional<std::optional<T>>;

struct ActivityUpdate {
  ActivityField<std::string> title{};
  ActivityField<std::string> kind{};
  ActivityField<std::string> status{};
  ActivityField<std::vector<Location>> locations{};
  ActivityField<std::vector<ToolContent>> content{};
  ActivityField<rpc::Raw> raw_input{};
  ActivityField<rpc::Raw> raw_output{};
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
    enum class Escape { Text, Initial, Intermediate, Csi, String, StringEnd };
    ToolCall tool;
    bool cancellable = false;
    Escape escape = Escape::Text;

    std::string terminal_text(std::string_view bytes);
  };

  Activity& get_or_create(const ActivityId& id);
  Activity& apply_update(const ActivityId& id, ActivityUpdate& update);
  void update_cancel_candidates(const ActivityId& id, const Activity& activity);

  std::map<ActivityId, Activity> activities_;
  std::set<ActivityId> cancel_candidates_;
  std::map<rpc::Id, ActivityId> pending_cancellations_;
};

}  // namespace mitten::acp_v1
