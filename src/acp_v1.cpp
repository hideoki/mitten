#include "acp_v1.hpp"

#include <algorithm>
#include <utility>

#ifndef MITTEN_VERSION
#define MITTEN_VERSION "0.1.0"
#endif

namespace mitten::acp_v1 {
namespace {

constexpr int PROTOCOL_VERSION = 1;
constexpr int AUTH_REQUIRED = -32000;
constexpr int REQUEST_CANCELLED = -32800;

}  // namespace

namespace wire {

struct Implementation {
  std::string name;
  std::optional<std::string> title;
  std::string version;
};

struct ClientCapabilities {};

struct InitializeParams {
  int protocolVersion = PROTOCOL_VERSION;
  ClientCapabilities clientCapabilities{};
  Implementation clientInfo{"mitten", "mitten", MITTEN_VERSION};
};

struct InitializeResult {
  int protocolVersion{};
  std::optional<Implementation> agentInfo;
  std::vector<AuthMethod> authMethods;
};

struct NewSessionParams {
  std::string_view cwd;
  std::vector<rpc::Raw> mcpServers{};
};

struct SessionId {
  std::string sessionId;
};

struct PromptParams {
  std::string_view sessionId;
  std::array<Content, 1> prompt;
};

struct PromptResult {
  std::string stopReason;
};

struct AuthenticateParams {
  std::string_view methodId;
};

struct UpdateKind {
  std::string sessionUpdate;
};

struct ContentUpdate {
  Content content;
};

struct CommandsUpdate {
  std::vector<Command> availableCommands;
};

struct CancelRequest {
  std::optional<rpc::Id> requestId;
};

struct PermissionOutcome {
  std::string_view outcome;
  std::optional<std::string> optionId;
};

struct PermissionResult {
  PermissionOutcome outcome;
};

}  // namespace wire

namespace {

bool is_active(const ToolCall& tool) {
  return !tool.status || *tool.status == "pending" || *tool.status == "in_progress";
}

}  // namespace

using namespace wire;

Client::Client(std::string cwd, Send send) : send_(std::move(send)), cwd_(std::move(cwd)) {}

void Client::start() {
  if (!request("initialize", InitializeParams{})) {
    transport_error();
  }
}

void Client::create_session() {
  state_ = State::CreatingSession;
  status_ = "Creating session";
  if (!request("session/new", NewSessionParams{cwd_, {}})) {
    transport_error();
  }
}

bool Client::submit(std::string prompt) {
  if (state_ != State::Ready) {
    report("Agent is not ready for a prompt");
    return false;
  }
  if (!request("session/prompt", PromptParams{session_id_, {Content{"text", prompt, {}}}})) {
    report("Could not send prompt. Agent connection is closed or the message exceeds the transport limit.");
    return false;
  }
  turn_tools_.clear();
  state_ = State::Running;
  status_ = "Running";
  events_.emplace_back(Message{Message::Role::User, std::move(prompt)});
  return true;
}

void Client::cancel() {
  if (state_ != State::Running) {
    return;
  }
  if (!send(rpc::Request<SessionId>{.id = {}, .method = "session/cancel", .params = {session_id_}})) {
    transport_error();
    return;
  }

  state_ = State::Cancelling;
  status_ = "Cancelling";
  for (auto& [id, tool] : turn_tools_) {
    if (is_active(tool)) {
      tool.status = "cancelled";
      events_.emplace_back(tool);
    }
  }
  cancel_permissions();
}

void Client::authenticate(std::string_view method) {
  if (state_ != State::AuthenticationRequired) {
    report("No authentication request is pending");
    return;
  }
  const auto found = std::ranges::find(auth_methods_, method, &AuthMethod::id);
  if (found == auth_methods_.end() || (found->type && *found->type != "agent")) {
    report("Select a listed agent authentication method, or sign in outside mitten and start it again");
    return;
  }

  state_ = State::Authenticating;
  status_ = "Authenticating";
  if (!request("authenticate", AuthenticateParams{method})) {
    transport_error();
  }
}

const PermissionRequest* Client::permission() const {
  return permissions_.empty() ? nullptr : &permissions_.front().request;
}

std::optional<std::uint64_t> Client::permission_sequence() const {
  if (permissions_.empty()) {
    return {};
  }
  return permissions_.front().sequence;
}

void Client::choose_permission(std::size_t index) {
  if (permissions_.empty() || index >= permissions_.front().request.options.size()) {
    return;
  }
  const auto& pending = permissions_.front();
  if (answer_permission(pending.id, pending.request.options[index].optionId)) {
    permissions_.pop_front();
  } else {
    transport_error();
  }
}

void Client::receive(std::string_view line) {
  const auto message = rpc::parse(line);
  if (!message) {
    report("Invalid agent message: " + message.error());
    return;
  }
  if (!message->method) {
    on_response(*message);
  } else if (message->id) {
    on_request(*message->id, *message->method, message->params.str);
  } else {
    on_notification(*message->method, message->params.str);
  }
}

void Client::on_response(const rpc::Incoming& message) {
  if (!pending_ || message.id != pending_) {
    return;
  }
  pending_.reset();

  if (message.error) {
    const auto& error = *message.error;
    if (state_ == State::Cancelling && error.code == REQUEST_CANCELLED) {
      state_ = State::Ready;
      status_ = "Ready · cancelled";
      return;
    }

    const bool in_turn = state_ == State::Running || state_ == State::Cancelling;
    if (in_turn) {
      cancel_permissions();
      if (state_ == State::Failed) {
        return;
      }
    }

    const bool can_authenticate = state_ != State::Starting && error.code == AUTH_REQUIRED;
    if (can_authenticate || state_ == State::Authenticating) {
      state_ = State::AuthenticationRequired;
      status_ = "Authentication required";
      report("Agent: " + error.message + "\nUse /auth to list available sign-in methods.");
    } else {
      state_ = in_turn ? State::Ready : State::Failed;
      status_ = in_turn ? "Ready · prompt failed" : "Setup failed";
      report("Agent error " + std::to_string(error.code) + ": " + error.message);
    }
    early_updates_.clear();
    return;
  }

  switch (state_) {
    case State::Starting: {
      auto result = rpc::read<InitializeResult>(message.result.str);
      if (!result || result->protocolVersion == 0) {
        disconnected("Invalid initialize response");
        return;
      }
      if (result->protocolVersion != PROTOCOL_VERSION) {
        disconnected("Agent selected unsupported ACP v" + std::to_string(result->protocolVersion));
        return;
      }
      if (result->agentInfo) {
        const auto& info = *result->agentInfo;
        agent_ = info.title.value_or(info.name);
      }
      auth_methods_ = std::move(result->authMethods);
      create_session();
      break;
    }
    case State::Authenticating:
      if (session_id_.empty()) {
        create_session();
      } else {
        state_ = State::Ready;
        status_ = "Ready";
      }
      break;
    case State::CreatingSession: {
      auto result = rpc::read<SessionId>(message.result.str);
      if (!result || result->sessionId.empty()) {
        disconnected("Invalid session/new response");
        return;
      }
      session_id_ = std::move(result->sessionId);
      state_ = State::Ready;
      status_ = "Ready";
      for (const auto& update : std::exchange(early_updates_, {})) {
        on_session_update(update);
      }
      break;
    }
    case State::Running:
    case State::Cancelling: {
      cancel_permissions();
      if (state_ == State::Failed) {
        return;
      }
      const auto result = rpc::read<PromptResult>(message.result.str);
      state_ = State::Ready;
      if (!result || result->stopReason.empty()) {
        status_ = "Ready · invalid prompt response";
        report("Invalid session/prompt response");
      } else if (result->stopReason == "end_turn") {
        status_ = "Ready";
      } else {
        status_ = "Ready · " + result->stopReason;
      }
      break;
    }
    default:
      break;
  }
}

void Client::on_request(const rpc::Id& id, std::string_view method, std::string_view params) {
  if (method != "session/request_permission") {
    respond_error(id, -32601, "Method not supported");
    return;
  }

  auto permission = rpc::read<PermissionRequest>(params);
  if (!permission || permission->sessionId != session_id_ || session_id_.empty() ||
      permission->toolCall.toolCallId.empty() || permission->options.empty() ||
      std::ranges::any_of(permission->options, [](const PermissionOption& option) {
        return option.optionId.empty() || option.name.empty() || option.kind.empty();
      })) {
    respond_error(id, -32602, "Invalid permission request");
    return;
  }
  if (state_ != State::Running) {
    if (!answer_permission(id, {})) {
      transport_error();
    }
    return;
  }
  if (std::ranges::any_of(permissions_, [&](const PendingPermission& entry) { return entry.id == id; })) {
    return;
  }
  update_tool(permission->toolCall);
  permission->toolCall = turn_tools_.at(permission->toolCall.toolCallId);
  permissions_.push_back({id, ++permission_sequence_, std::move(*permission)});
}

void Client::on_notification(std::string_view method, std::string_view params) {
  if (method == "$/cancel_request") {
    const auto cancel = rpc::read<CancelRequest>(params);
    if (!cancel || !cancel->requestId) {
      return;
    }
    const auto found = std::ranges::find(permissions_, *cancel->requestId, &PendingPermission::id);
    if (found != permissions_.end()) {
      if (answer_permission(found->id, {})) {
        permissions_.erase(found);
      } else {
        transport_error();
      }
    }
    return;
  }
  if (method != "session/update") {
    return;
  }

  auto update = rpc::read<SessionUpdate>(params);
  if (!update || update->sessionId.empty() || update->update.str.empty()) {
    report("Invalid session/update notification");
    return;
  }
  if (state_ == State::CreatingSession) {
    if (early_updates_.size() < 128) {
      early_updates_.push_back(std::move(*update));
    }
  } else {
    on_session_update(*update);
  }
}

void Client::on_session_update(const SessionUpdate& update) {
  if (session_id_.empty() || update.sessionId != session_id_) {
    return;
  }

  const auto kind = rpc::read<UpdateKind>(update.update.str);
  if (!kind) {
    return;
  }
  if (kind->sessionUpdate == "available_commands_update") {
    if (auto data = rpc::read<CommandsUpdate>(update.update.str)) {
      commands_ = std::move(data->availableCommands);
    }
  } else if (kind->sessionUpdate == "tool_call" || kind->sessionUpdate == "tool_call_update") {
    if (const auto data = rpc::read<ToolCall>(update.update.str); data && !data->toolCallId.empty()) {
      update_tool(*data, kind->sessionUpdate == "tool_call");
    }
  } else if (kind->sessionUpdate == "agent_message_chunk" || kind->sessionUpdate == "agent_thought_chunk") {
    if (const auto data = rpc::read<ContentUpdate>(update.update.str); data && !data->content.type.empty()) {
      const auto role = kind->sessionUpdate == "agent_message_chunk" ? Message::Role::Agent : Message::Role::Thought;
      const auto& content = data->content;
      auto text = content.type == "text" ? content.text.value_or("") : "[" + content.type + "]";
      if (content.type != "text" && content.uri) {
        text += " " + *content.uri;
      }
      if (!text.empty()) {
        events_.emplace_back(Message{role, std::move(text), true});
      }
    }
  }
}

void Client::update_tool(const ToolCall& update, bool initial) {
  auto [entry, inserted] = turn_tools_.try_emplace(update.toolCallId, update);
  auto& tool = entry->second;
  if (!inserted) {
    if (update.title) tool.title = update.title;
    if (update.kind) tool.kind = update.kind;
    if (update.status) tool.status = update.status;
    if (update.locations) tool.locations = update.locations;
    if (update.content) tool.content = update.content;
    if (update.rawInput) tool.rawInput = update.rawInput;
  }
  if (initial && !tool.status) {
    tool.status = "pending";
  }
  events_.emplace_back(tool);
}

void Client::cancel_permissions() {
  while (!permissions_.empty()) {
    if (!answer_permission(permissions_.front().id, {})) {
      transport_error();
      return;
    }
    permissions_.pop_front();
  }
}

bool Client::answer_permission(const rpc::Id& id, std::optional<std::string> option) {
  const auto outcome = option ? "selected" : "cancelled";
  return send(rpc::Response<PermissionResult>{.id = id, .result = {{outcome, std::move(option)}}});
}

void Client::respond_error(const rpc::Id& id, int code, std::string message) {
  if (!send(rpc::ErrorResponse{.id = id, .error = {code, std::move(message)}})) {
    transport_error();
  }
}

void Client::transport_error() { disconnected("Could not send a JSON-RPC message to the agent"); }

void Client::disconnected(std::string reason) {
  state_ = State::Failed;
  status_ = "Disconnected";
  pending_.reset();
  permissions_.clear();
  early_updates_.clear();
  report(std::move(reason));
}

void Client::report(std::string text) { events_.emplace_back(Message{Message::Role::System, std::move(text)}); }

std::vector<Event> Client::take_events() { return std::exchange(events_, {}); }

}  // namespace mitten::acp_v1
