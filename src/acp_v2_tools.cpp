#include <algorithm>
#include <glaze/base64/base64.hpp>
#include <set>

#include "acp_patch_wire.hpp"
#include "acp_session.hpp"
#include "acp_wire.hpp"

namespace mitten::acp::wire::v2 {

struct ToolUpdate {
  std::string tool_call_id;
  rpc::Raw name;
  rpc::Raw title;
  rpc::Raw kind;
  rpc::Raw status;
  rpc::Raw locations;
  rpc::Raw content;
  rpc::Raw raw_input;
  rpc::Raw raw_output;
  rpc::Raw capabilities;
  rpc::Raw _meta;
};

struct PermissionParams {
  std::string session_id;
  std::string title;
  std::optional<std::string> description;
  std::optional<rpc::Raw> subject;
  std::vector<acp::PermissionOption> options;
};

struct PermissionSubject {
  std::string type;
};

struct ToolPermissionSubject {
  rpc::Raw tool_call;
  rpc::Raw _meta;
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

}  // namespace mitten::acp::wire::v2

template <>
struct glz::meta<mitten::acp::wire::v2::ToolUpdate> {
  static constexpr std::string rename_key(std::string_view key) {
    return key == "_meta" ? std::string(key) : glz::to_camel_case(key);
  }
};
template <>
struct glz::meta<mitten::acp::wire::v2::PermissionParams> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::v2::ToolPermissionSubject> {
  using T = mitten::acp::wire::v2::ToolPermissionSubject;
  static constexpr auto value = glz::object("toolCall", &T::tool_call, "_meta", &T::_meta);
};
template <>
struct glz::meta<mitten::acp::wire::v2::CommandPermissionSubject> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::v2::BackgroundItem> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::v2::TerminalUpdate> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::v2::TerminalChunk> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::v2::ExitStatus> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::v2::SubagentUpdate> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::v2::CancelTool> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::v2::CancelTerminal> : glz::camel_case {};

namespace mitten::acp {
namespace {

namespace v2 = wire::v2;
using wire::read_patch;

// Activity updates treat a malformed field as omitted, as the schema's default-on-error rule requires. Permission
// subjects reject a tool call with a malformed field, so this decoder also records whether any field was malformed.
template <class T>
Patch<T> decode_patch(const rpc::Raw& raw, bool& malformed) {
  auto patch = read_patch<T>(raw);
  if (!patch) malformed = true;
  return std::move(patch).value_or(Patch<T>{});
}

template <class T>
Patch<T> decode_patch(const rpc::Raw& raw) {
  return read_patch<T>(raw).value_or(Patch<T>{});
}

// `null` capabilities withdraw cancellation, while omitted ones keep the previous capability.
std::optional<bool> cancel_capability(const Patch<v2::CancelCapabilities>& patch) {
  if (!patch) return {};
  return *patch && (*patch)->cancel.has_value();
}

bool valid_metadata(const rpc::Raw& raw) { return raw.str.empty() || raw.str == "null" || raw.str.starts_with('{'); }

struct ToolPatch {
  ActivityUpdate update;
  bool malformed = false;
};

ToolPatch decode_tool_patch(const v2::ToolUpdate& update) {
  bool malformed = false;
  ActivityUpdate patch{
      .title = decode_patch<std::string>(update.title, malformed),
      .kind = decode_patch<std::string>(update.kind, malformed),
      .status = decode_patch<std::string>(update.status, malformed),
      .locations = decode_patch<std::vector<Location>>(update.locations, malformed),
      .content = decode_patch<std::vector<ToolContent>>(update.content, malformed),
      .raw_input = decode_patch<rpc::Raw>(update.raw_input, malformed),
      .raw_output = decode_patch<rpc::Raw>(update.raw_output, malformed),
      .cancellable = cancel_capability(decode_patch<v2::CancelCapabilities>(update.capabilities, malformed))};
  // `name` has no activity field, but a permission subject must still carry a valid one.
  decode_patch<std::string>(update.name, malformed);
  return {std::move(patch), malformed || !valid_metadata(update._meta)};
}

bool valid_permission_content(const ToolContent& item) {
  if (item.type == "content") {
    return item.content && !item.content->type.empty() && (item.content->type != "text" || item.content->text);
  }
  if (item.type == "terminal") return item.terminal_reference().has_value();
  if (item.type == "diff") {
    if (item.patch && (item.patch->format.empty() || item.patch->text.empty())) return false;
    if (!item.changes) return item.path && !item.path->empty();
    return !item.changes->empty() && std::ranges::all_of(*item.changes, [](const FileChange& change) {
      if (change.operation.empty() || change.path.empty()) return false;
      return (change.operation != "move" && change.operation != "copy") ||
             (change.old_path && !change.old_path->empty());
    });
  }
  return !item.type.empty();
}

bool valid_permission_tool_patch(const ToolPatch& tool) {
  const auto& patch = tool.update;
  if (tool.malformed) return false;
  if (patch.locations && *patch.locations && !std::ranges::all_of(**patch.locations, [](const Location& location) {
        return !location.path.empty() && !location.path.contains('\0') && (!location.line || *location.line > 0);
      })) {
    return false;
  }
  return !patch.content || !*patch.content || std::ranges::all_of(**patch.content, valid_permission_content);
}

std::optional<std::string> terminal_bytes(std::string_view encoded) {
  if (encoded.size() % 4 != 0) return {};
  auto digits = encoded;
  if (digits.ends_with('=')) digits.remove_suffix(digits.ends_with("==") ? 2 : 1);
  if (digits.find_first_not_of(glz::base64_chars) != digits.npos) return {};
  return glz::read_base64(digits);
}

Patch<std::vector<Location>> decode_terminal_cwd(const rpc::Raw& raw) {
  return decode_patch<std::string>(raw).transform([](std::optional<std::string> directory) {
    return directory.transform([](std::string path) { return std::vector{Location{std::move(path), {}}}; });
  });
}

Patch<std::string> decode_terminal_exit(const rpc::Raw& raw) {
  return decode_patch<v2::ExitStatus>(raw).transform([](const std::optional<v2::ExitStatus>& exit) {
    return exit.transform([](const v2::ExitStatus& value) {
      std::string status = "exited";
      if (value.exit_code) status += " (" + std::to_string(*value.exit_code) + ")";
      if (value.signal) status += " " + *value.signal;
      return status;
    });
  });
}

std::optional<std::string> decode_terminal_output(const rpc::Raw& patch) {
  if (patch.str == "null") return std::string{};
  if (const auto output = rpc::read<v2::Output>(patch.str); output && output->data) {
    return terminal_bytes(*output->data);
  }
  return {};
}

bool valid_permission_options(const std::vector<PermissionOption>& options) {
  std::set<std::string_view> ids;
  return !options.empty() && std::ranges::all_of(options, [&](const PermissionOption& option) {
    return !option.option_id.empty() && !option.name.empty() && !option.kind.empty() && ids.insert(option.option_id).second;
  });
}

}  // namespace

const ToolCall* Session::on_v2_tool_update(std::string_view kind, std::string_view payload) {
  auto update = rpc::read<v2::ToolUpdate>(payload);
  if (!update || update->tool_call_id.empty()) return nullptr;

  if (kind == "tool_call_content_chunk") {
    auto content = rpc::read<ToolContent>(update->content.str);
    if (!content || content->type.empty()) return nullptr;
    activities_.append_tool_content(update->tool_call_id, *content);
    emit(ToolContentChunk{std::move(update->tool_call_id), std::move(*content)});
    return nullptr;
  }

  return &merge_v2_tool_patch(std::move(update->tool_call_id), decode_tool_patch(*update).update);
}

const ToolCall& Session::merge_v2_tool_patch(std::string tool_call_id, ActivityUpdate patch) {
  const auto& tool = activities_.merge({ActivityKind::Tool, std::move(tool_call_id)}, std::move(patch));
  emit(tool);
  return tool;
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
    answer_permission(id, {});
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
      auto update = rpc::read<v2::ToolUpdate>(details ? std::string_view(details->tool_call.str) : std::string_view{});
      if (!details || !valid_metadata(details->_meta) || !update || update->tool_call_id.empty()) {
        respond_error(id, -32602, "Invalid permission tool call");
        return;
      }
      auto patch = decode_tool_patch(*update);
      if (!valid_permission_tool_patch(patch)) {
        respond_error(id, -32602, "Invalid permission tool call");
        return;
      }
      if (resuming) {
        resume_tool = std::move(details->tool_call);
      } else {
        request.subject = merge_v2_tool_patch(std::move(update->tool_call_id), std::move(patch.update));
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
      answer_permission(id, {});
      return;
    }
    request.raw_subject = std::move(permission->subject);
  }

  permissions_.push_back({id, ++permission_sequence_, std::move(request)});
  record_permission(permissions_.back());
  if (resuming) {
    // Place live permission requests alongside staged notifications after the resume succeeds.
    stage_open_update({std::move(permission->session_id), std::move(resume_tool)}, permission_sequence_);
  }
}

void Session::on_v2_terminal_update(std::string_view kind, std::string_view payload) {
  if (kind == "terminal_output_chunk") {
    const auto chunk = rpc::read<v2::TerminalChunk>(payload);
    if (!chunk || chunk->terminal_id.empty() || !chunk->data) return;
    if (const auto bytes = terminal_bytes(*chunk->data)) {
      emit(TerminalOutputChunk{chunk->terminal_id, activities_.append_terminal_output(chunk->terminal_id, *bytes)});
    }
    return;
  }

  const auto update = rpc::read<v2::TerminalUpdate>(payload);
  if (!update || update->terminal_id.empty()) return;
  ActivityUpdate patch{.title = decode_patch<std::string>(update->command),
                       .status = decode_terminal_exit(update->exit_status),
                       .locations = decode_terminal_cwd(update->cwd),
                       .cancellable = cancel_capability(decode_patch<v2::CancelCapabilities>(update->capabilities))};
  emit(activities_.merge_terminal(update->terminal_id, std::move(patch), decode_terminal_output(update->output)));
}

void Session::on_v2_subagent_update(std::string_view payload, bool replaying) {
  const auto update = rpc::read<v2::SubagentUpdate>(payload);
  if (!update || update->session_id.empty() || update->session_id == session_id_) return;
  const ActivityId id{ActivityKind::Subagent, update->session_id};
  ActivityUpdate patch{.title = decode_patch<std::string>(update->title)};
  if (!replaying) {
    patch.cancellable = cancel_capability(decode_patch<v2::CancelCapabilities>(update->capabilities));
    if (update->state.str == "null") {
      patch.status = clear_patch<std::string>();
    } else if (auto state = rpc::read<v2::SubagentState>(update->state.str); state && !state->state.empty()) {
      patch.status.emplace(std::move(state->state));
    }
  }
  emit(activities_.merge(id, std::move(patch)));
}

void Session::on_v2_subagent_state(std::string_view session_id, std::string_view payload) {
  if (auto state = rpc::read<v2::SubagentState>(payload); state && !state->state.empty()) {
    if (const auto* child = activities_.update_subagent_state(session_id, std::move(state->state))) emit(*child);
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
  return use_v2() && activities_.find({ActivityKind::Subagent, std::string(id)});
}

bool Session::activity_cancellation_available() const { return use_v2() && can_submit() && !session_id_.empty(); }

std::set<ActivityId> Session::cancellable_activities() const {
  return activity_cancellation_available() ? activities_.cancellable_activities() : std::set<ActivityId>{};
}

bool Session::can_cancel_activity(const ActivityId& id) const {
  return activity_cancellation_available() && activities_.can_cancel(id);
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
      sent = send_cancel(id.id).has_value();
      break;
    case ActivityKind::Unknown:
      return false;
  }
  if (pending) activities_.track_cancellation(std::move(*pending), id);
  if (!sent) report("Could not send the activity cancellation to the agent.");
  return sent;
}

bool Session::on_v2_activity_response(const rpc::Incoming& message) {
  if (!message.id || !activities_.finish_cancellation(*message.id)) return false;
  if (message.error) {
    report("Stop failed: " + message.error->message);
  } else if (!rpc::read<v2::Capability>(message.result.str)) {
    report("Invalid stop response from the agent.");
  }
  return true;
}

}  // namespace mitten::acp
