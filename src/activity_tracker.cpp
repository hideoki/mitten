#include "activity_tracker.hpp"

#include <algorithm>
#include <utility>

namespace mitten::acp_v1 {
namespace {

template <class T>
void apply_patch(std::optional<T>& field, ActivityField<T>& patch) {
  if (patch) field = std::move(*patch);
}

}  // namespace

ActivityTracker::Activity& ActivityTracker::get_or_create(const ActivityId& id) {
  auto [entry, inserted] = activities_.try_emplace(id);
  if (inserted) {
    auto& tool = entry->second.tool;
    tool.tool_call_id = id.id;
    tool.source = id.kind;
    tool.join_content_text = id.kind == ActivityKind::Tool;
  }
  return entry->second;
}

ActivityTracker::Activity& ActivityTracker::apply_update(const ActivityId& id, ActivityUpdate& update) {
  auto& activity = get_or_create(id);
  auto& tool = activity.tool;
  apply_patch(tool.title, update.title);
  apply_patch(tool.kind, update.kind);
  apply_patch(tool.status, update.status);
  apply_patch(tool.locations, update.locations);
  apply_patch(tool.content, update.content);
  apply_patch(tool.raw_input, update.raw_input);
  apply_patch(tool.raw_output, update.raw_output);
  if (update.cancellable) activity.cancellable = *update.cancellable;
  update_cancel_candidates(id, activity);
  return activity;
}

const ToolCall& ActivityTracker::merge(const ActivityId& id, ActivityUpdate update) {
  return apply_update(id, update).tool;
}

const ToolCall* ActivityTracker::find(const ActivityId& id) const {
  const auto entry = activities_.find(id);
  return entry == activities_.end() ? nullptr : &entry->second.tool;
}

void ActivityTracker::append_tool_content(std::string_view id, const ToolContent& content) {
  auto& tool = get_or_create({ActivityKind::Tool, std::string(id)}).tool;
  if (!tool.content) tool.content.emplace();
  tool.content->push_back(content);
}

// Keep the escape parser across output chunks. A replacement snapshot starts over.
std::string ActivityTracker::Activity::terminal_text(std::string_view bytes) {
  std::string text;
  for (const unsigned char byte : bytes) {
    switch (escape) {
      case Escape::Text:
        if (byte == 0x1b)
          escape = Escape::Initial;
        else if (byte == '\n' || byte == '\t' || (byte >= 32 && byte != 127))
          text += static_cast<char>(byte);
        break;
      case Escape::Initial:
        if (byte == '[')
          escape = Escape::Csi;
        else if (byte == ']' || byte == 'P' || byte == '^' || byte == '_' || byte == 'X')
          escape = Escape::String;
        else if (byte >= 0x20 && byte <= 0x2f)
          escape = Escape::Intermediate;
        else if (byte != 0x1b)
          escape = Escape::Text;
        break;
      case Escape::Intermediate:
      case Escape::Csi:
        if (byte == 0x1b)
          escape = Escape::Initial;
        else if (byte >= (escape == Escape::Csi ? 0x40 : 0x30) && byte <= 0x7e)
          escape = Escape::Text;
        break;
      case Escape::String:
        if (byte == 0x07)
          escape = Escape::Text;
        else if (byte == 0x1b)
          escape = Escape::StringEnd;
        break;
      case Escape::StringEnd:
        if (byte == '\\' || byte == 0x07)
          escape = Escape::Text;
        else if (byte != 0x1b)
          escape = Escape::String;
        break;
    }
  }
  return text;
}

std::string ActivityTracker::append_terminal_output(std::string_view id, std::string_view bytes) {
  return get_or_create({ActivityKind::Terminal, std::string(id)}).terminal_text(bytes);
}

ToolCall ActivityTracker::merge_terminal(std::string_view id, ActivityUpdate update,
                                         const std::optional<std::string>& output) {
  auto& terminal = apply_update({ActivityKind::Terminal, std::string(id)}, update);
  // Snapshot output belongs to this event. Retain only the escape state.
  auto event = terminal.tool;
  if (output) {
    terminal.escape = Activity::Escape::Text;
    event.terminal_output = terminal.terminal_text(*output);
  }
  return event;
}

const ToolCall* ActivityTracker::update_subagent_state(std::string_view id, std::string status) {
  const auto child = activities_.find({ActivityKind::Subagent, std::string(id)});
  if (child == activities_.end()) return nullptr;
  child->second.tool.status = std::move(status);
  return &child->second.tool;
}

void ActivityTracker::update_cancel_candidates(const ActivityId& id, const Activity& activity) {
  const auto& status = activity.tool.status;
  const bool finished =
      (id.kind == ActivityKind::Terminal && status.has_value()) ||
      (id.kind == ActivityKind::Tool && (status == "completed" || status == "failed" || status == "cancelled"));
  if (activity.cancellable && !finished) {
    cancel_candidates_.insert(id);
  } else {
    cancel_candidates_.erase(id);
  }
}

std::set<ActivityId> ActivityTracker::cancellable_activities() const {
  auto candidates = cancel_candidates_;
  for (const auto& [request, id] : pending_cancellations_) candidates.erase(id);
  return candidates;
}

bool ActivityTracker::can_cancel(const ActivityId& id) const {
  return cancel_candidates_.contains(id) &&
         std::ranges::none_of(pending_cancellations_, [&](const auto& request) { return request.second == id; });
}

void ActivityTracker::track_cancellation(rpc::Id request, const ActivityId& id) {
  pending_cancellations_.emplace(std::move(request), id);
}

bool ActivityTracker::finish_cancellation(const rpc::Id& request) { return pending_cancellations_.erase(request) != 0; }

void ActivityTracker::clear_pending_cancellations() { pending_cancellations_.clear(); }

void ActivityTracker::clear() {
  activities_.clear();
  cancel_candidates_.clear();
  clear_pending_cancellations();
}

}  // namespace mitten::acp_v1
