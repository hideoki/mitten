#include <algorithm>
#include <set>

#include "acp_v1.hpp"
#include "acp_v1_wire.hpp"

namespace mitten::acp_v2::wire {

struct ToolUpdate {
  std::string tool_call_id;
  rpc::Raw title;
  rpc::Raw kind;
  rpc::Raw status;
  rpc::Raw locations;
  rpc::Raw content;
  rpc::Raw raw_input;
  rpc::Raw raw_output;
  rpc::Raw capabilities;
};

struct PermissionParams {
  std::string session_id;
  std::string title;
  std::optional<std::string> description;
  std::optional<rpc::Raw> subject;
  std::vector<acp_v1::PermissionOption> options;
};

struct PermissionSubject {
  std::string type;
};

struct ToolPermissionSubject {
  rpc::Raw tool_call;
};

struct CommandPermissionSubject {
  std::string command;
  std::string cwd;
  std::optional<std::string> tool_call_id;
  std::optional<std::string> terminal_id;
};

struct Capability {};

struct CancelCapabilities {
  std::optional<Capability> cancel;
};

struct BackgroundItem {
  std::string type;
  std::string tool_call_id;
  std::string terminal_id;
  std::string session_id;
};

struct TerminalUpdate {
  std::string terminal_id;
  rpc::Raw command;
  rpc::Raw cwd;
  rpc::Raw output;
  rpc::Raw exit_status;
  rpc::Raw capabilities;
};

struct TerminalChunk {
  std::string terminal_id;
  std::optional<std::string> data;
};

struct Output {
  std::optional<std::string> data;
};

struct ExitStatus {
  std::optional<int> exit_code;
  std::optional<std::string> signal;
};

struct SubagentUpdate {
  std::string session_id;
  rpc::Raw title;
  rpc::Raw state;
  rpc::Raw capabilities;
};

struct SubagentState {
  std::string state;
};

struct CancelTool {
  std::string_view session_id;
  std::string_view tool_call_id;
};

struct CancelTerminal {
  std::string_view session_id;
  std::string_view terminal_id;
};

}  // namespace mitten::acp_v2::wire

template <>
struct glz::meta<mitten::acp_v2::wire::ToolUpdate> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v2::wire::PermissionParams> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v2::wire::ToolPermissionSubject> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v2::wire::CommandPermissionSubject> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v2::wire::BackgroundItem> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v2::wire::TerminalUpdate> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v2::wire::TerminalChunk> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v2::wire::ExitStatus> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v2::wire::SubagentUpdate> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v2::wire::CancelTool> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v2::wire::CancelTerminal> : glz::camel_case {};

namespace mitten::acp_v1 {
namespace {

namespace v2 = acp_v2::wire;

template <class T>
void apply_patch(std::optional<T>& field, const rpc::Raw& patch) {
  if (patch.str == "null") {
    field.reset();
  } else if (auto value = rpc::read<T>(patch.str)) {
    field = std::move(*value);
  }
}

void patch_cancel(bool& cancellable, const rpc::Raw& patch) {
  if (patch.str == "null") {
    cancellable = false;
  } else if (const auto caps = rpc::read<v2::CancelCapabilities>(patch.str)) {
    cancellable = caps->cancel.has_value();
  }
}

std::optional<std::string> terminal_bytes(std::string_view encoded) {
  if (encoded.size() % 4 != 0) return {};
  auto digits = encoded;
  if (digits.ends_with('=')) digits.remove_suffix(digits.ends_with("==") ? 2 : 1);
  if (digits.find_first_not_of(glz::base64_chars) != digits.npos) return {};
  return glz::read_base64(digits);
}

bool valid_permission_options(const std::vector<PermissionOption>& options) {
  std::set<std::string_view> ids;
  return !options.empty() && std::ranges::all_of(options, [&](const PermissionOption& option) {
    return !option.option_id.empty() && !option.name.empty() && !option.kind.empty() && ids.insert(option.option_id).second;
  });
}

}  // namespace

Session::Activity& Session::activity(const ActivityId& id) {
  auto [entry, inserted] = activities_.try_emplace(id);
  if (inserted) {
    entry->second.tool.tool_call_id = id.id;
    entry->second.tool.source = id.kind;
  }
  return entry->second;
}

const ToolCall* Session::on_v2_tool_update(std::string_view kind, std::string_view payload) {
  auto update = rpc::read<v2::ToolUpdate>(payload);
  if (!update || update->tool_call_id.empty()) return nullptr;

  if (kind == "tool_call_content_chunk") {
    auto content = rpc::read<ToolContent>(update->content.str);
    if (!content || content->type.empty()) return nullptr;
    auto& tool = activity({ActivityKind::Tool, update->tool_call_id}).tool;
    tool.join_content_text = true;
    if (!tool.content) tool.content.emplace();
    tool.content->push_back(*content);
    emit(ToolContentChunk{std::move(update->tool_call_id), std::move(*content)});
    return nullptr;
  }

  const ActivityId id{ActivityKind::Tool, std::move(update->tool_call_id)};
  auto& item = activity(id);
  auto& tool = item.tool;
  tool.join_content_text = true;
  apply_patch(tool.title, update->title);
  apply_patch(tool.kind, update->kind);
  apply_patch(tool.status, update->status);
  apply_patch(tool.locations, update->locations);
  apply_patch(tool.content, update->content);
  apply_patch(tool.raw_input, update->raw_input);
  apply_patch(tool.raw_output, update->raw_output);
  patch_cancel(item.cancellable, update->capabilities);
  update_activity_cancel_candidates(id, item);
  emit(tool);
  return &tool;
}

void Session::on_v2_permission_request(const rpc::Id& id, std::string_view params) {
  if (std::ranges::contains(permissions_, id, &PendingPermission::id)) return;
  auto permission = rpc::read<v2::PermissionParams>(params);
  if (!permission || permission->session_id.empty() || permission->title.empty() ||
      !valid_permission_options(permission->options)) {
    respond_error(id, -32602, "Invalid permission request");
    return;
  }
  const bool resuming = permission->session_id == opening_id();
  if (!resuming && (opening() || permission->session_id != attached_id())) {
    respond_error(id, -32602, "Invalid permission session");
    return;
  }
  if (state_ == State::ClosingSession) {
    if (!answer_permission(id, {})) transport_error();
    return;
  }

  PermissionRequest request{std::move(permission->title), std::move(permission->description), {},
                            std::move(permission->options)};
  rpc::Raw resume_tool;
  if (permission->subject) {
    const auto subject = rpc::read<v2::PermissionSubject>(permission->subject->str);
    if (!subject || subject->type.empty()) {
      respond_error(id, -32602, "Invalid permission subject");
      return;
    }
    if (subject->type == "tool_call") {
      auto details = rpc::read<v2::ToolPermissionSubject>(permission->subject->str);
      const auto payload = details ? std::string_view(details->tool_call.str) : std::string_view{};
      const auto update = rpc::read<v2::ToolUpdate>(payload);
      if (!details || !update || update->tool_call_id.empty()) {
        respond_error(id, -32602, "Invalid permission tool call");
        return;
      }
      if (resuming) {
        resume_tool = std::move(details->tool_call);
      } else if (const auto* tool = on_v2_tool_update("tool_call_update", payload)) {
        request.subject = *tool;
      }
    } else if (subject->type == "command") {
      auto command = rpc::read<v2::CommandPermissionSubject>(permission->subject->str);
      if (!command || command->command.empty() || command->command.contains('\0') ||
          !command->cwd.starts_with('/') || command->cwd.contains('\0')) {
        respond_error(id, -32602, "Invalid permission command or working directory");
        return;
      }
      request.subject = PermissionCommand{std::move(command->command), std::move(command->cwd),
                                          std::move(command->tool_call_id), std::move(command->terminal_id)};
    } else {
      if (!answer_permission(id, {})) transport_error();
      return;
    }
  }

  permissions_.push_back({id, ++permission_sequence_, std::move(request)});
  if (!resume_tool.str.empty()) {
    // Apply the subject alongside staged notifications in wire order, after the resume succeeds.
    stage_open_update({std::move(permission->session_id), std::move(resume_tool)}, permission_sequence_);
  }
}

// Keep the escape parser across output chunks. A replacement snapshot starts over.
std::string Session::Activity::terminal_text(std::string_view bytes) {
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

void Session::on_v2_terminal_update(std::string_view kind, std::string_view payload) {
  if (kind == "terminal_output_chunk") {
    const auto chunk = rpc::read<v2::TerminalChunk>(payload);
    if (!chunk || chunk->terminal_id.empty() || !chunk->data) return;
    if (const auto bytes = terminal_bytes(*chunk->data)) {
      auto& terminal = activity({ActivityKind::Terminal, chunk->terminal_id});
      emit(TerminalOutputChunk{chunk->terminal_id, terminal.terminal_text(*bytes)});
    }
    return;
  }

  const auto update = rpc::read<v2::TerminalUpdate>(payload);
  if (!update || update->terminal_id.empty()) return;
  const ActivityId id{ActivityKind::Terminal, update->terminal_id};
  auto& terminal = activity(id);
  auto& tool = terminal.tool;
  apply_patch(tool.title, update->command);
  if (update->cwd.str == "null")
    tool.locations.reset();
  else if (auto directory = rpc::read<std::string>(update->cwd.str)) {
    tool.locations = std::vector{Location{std::move(*directory), {}}};
  }
  if (update->exit_status.str == "null") {
    tool.status.reset();
  } else if (const auto exit = rpc::read<v2::ExitStatus>(update->exit_status.str)) {
    tool.status = "exited";
    if (exit->exit_code) *tool.status += " (" + std::to_string(*exit->exit_code) + ")";
    if (exit->signal) *tool.status += " " + *exit->signal;
  }
  patch_cancel(terminal.cancellable, update->capabilities);
  update_activity_cancel_candidates(id, terminal);
  auto event = tool;
  if (update->output.str == "null") {
    terminal.escape = Activity::Escape::Text;
    event.terminal_output.emplace();
  } else if (const auto output = rpc::read<v2::Output>(update->output.str); output && output->data) {
    if (const auto bytes = terminal_bytes(*output->data)) {
      terminal.escape = Activity::Escape::Text;
      event.terminal_output = terminal.terminal_text(*bytes);
    }
  }
  emit(std::move(event));
}

void Session::on_v2_subagent_update(std::string_view payload, bool replaying) {
  const auto update = rpc::read<v2::SubagentUpdate>(payload);
  if (!update || update->session_id.empty() || update->session_id == session_id_) return;
  const ActivityId id{ActivityKind::Subagent, update->session_id};
  auto& child = activity(id);
  apply_patch(child.tool.title, update->title);
  if (!replaying) {
    patch_cancel(child.cancellable, update->capabilities);
    update_activity_cancel_candidates(id, child);
    if (update->state.str == "null") {
      child.tool.status.reset();
    } else if (const auto state = rpc::read<v2::SubagentState>(update->state.str); state && !state->state.empty()) {
      child.tool.status = state->state;
    }
  }
  emit(child.tool);
}

void Session::on_v2_subagent_state(std::string_view session_id, std::string_view payload) {
  const auto child = activities_.find({ActivityKind::Subagent, std::string(session_id)});
  if (child == activities_.end()) return;
  if (const auto state = rpc::read<v2::SubagentState>(payload); state && !state->state.empty()) {
    child->second.tool.status = state->state;
    emit(child->second.tool);
  }
}

void Session::on_v2_background(const rpc::Raw& background) {
  const auto items = rpc::read<std::vector<rpc::Raw>>(background.str);
  if (!items) {
    background_.reset();
    return;
  }
  auto& activity = background_.emplace();
  activity.reserve(items->size());
  for (const auto& raw : *items) {
    const auto item = rpc::read<v2::BackgroundItem>(raw.str);
    if (!item || item->type.empty()) continue;
    if (item->type == "tool_call")
      activity.push_back({ActivityKind::Tool, item->tool_call_id});
    else if (item->type == "terminal")
      activity.push_back({ActivityKind::Terminal, item->terminal_id});
    else if (item->type == "subagent")
      activity.push_back({ActivityKind::Subagent, item->session_id});
    else
      activity.push_back({ActivityKind::Unknown, item->type});
  }
}

bool Session::owns_subagent(std::string_view id) const {
  return use_v2() && activities_.contains({ActivityKind::Subagent, std::string(id)});
}

void Session::update_activity_cancel_candidates(const ActivityId& id, const Activity& item) {
  const auto& status = item.tool.status;
  const bool finished = (id.kind == ActivityKind::Terminal && status.has_value()) ||
                        (id.kind == ActivityKind::Tool &&
                         (status == "completed" || status == "failed" || status == "cancelled"));
  if (item.cancellable && !finished) {
    activity_cancel_candidates_.insert(id);
  } else {
    activity_cancel_candidates_.erase(id);
  }
}

bool Session::activity_cancellation_available() const { return use_v2() && can_submit() && !session_id_.empty(); }

std::set<ActivityId> Session::cancellable_activities() const {
  if (!activity_cancellation_available()) return {};
  auto candidates = activity_cancel_candidates_;
  for (const auto& request : cancelling_activities_) candidates.erase(request.second);
  return candidates;
}

bool Session::can_cancel_activity(const ActivityId& id) const {
  if (!activity_cancellation_available() || !activity_cancel_candidates_.contains(id)) return false;
  return std::ranges::none_of(cancelling_activities_, [&](const auto& request) { return request.second == id; });
}

bool Session::cancel_activity(const ActivityId& id) {
  if (!can_cancel_activity(id)) return false;
  std::optional<rpc::Id> pending;
  bool sent = false;
  switch (id.kind) {
    case ActivityKind::Tool:
      sent = request("tool_call/cancel", v2::CancelTool{session_id_, id.id}, pending);
      break;
    case ActivityKind::Terminal:
      sent = request("terminal/cancel", v2::CancelTerminal{session_id_, id.id}, pending);
      break;
    case ActivityKind::Subagent:
      sent = send(rpc::Request<wire::SessionId>{.id = {}, .method = "session/cancel", .params = {id.id}});
      break;
    case ActivityKind::Unknown:
      return false;
  }
  if (pending) cancelling_activities_.emplace(std::move(*pending), id);
  if (!sent) transport_error();
  return sent;
}

bool Session::on_v2_activity_response(const rpc::Incoming& message) {
  if (!message.id || cancelling_activities_.erase(*message.id) == 0) return false;
  if (message.error) {
    report("Stop failed: " + message.error->message);
  } else if (!rpc::read<v2::Capability>(message.result.str)) {
    report("Invalid stop response from the agent.");
  }
  return true;
}

}  // namespace mitten::acp_v1
