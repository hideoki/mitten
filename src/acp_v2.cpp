#include <utility>

#include "acp_v1.hpp"
#include "acp_v1_wire.hpp"

#ifndef MITTEN_VERSION
#define MITTEN_VERSION "0.1.0"
#endif

namespace mitten::acp_v2::wire {

struct Empty {};

struct Implementation {
  std::string name;
  std::optional<std::string> title;
  std::string version;
};

struct InitializeParams {
  int protocol_version = 2;
  Empty capabilities;
  Implementation info{"mitten", "mitten", MITTEN_VERSION};
};

struct Version {
  int protocol_version{};
};

struct InitializeResult {
  Implementation info;
  struct Capabilities {
    std::optional<Empty> session;
  };
  std::optional<Capabilities> capabilities;
};

struct NewSessionParams {
  std::string_view cwd;
};

struct PromptParams {
  std::string_view session_id;
  struct Text {
    std::string_view type = "text";
    std::string_view text;
  };
  std::vector<Text> prompt;
};

struct PromptResult {
  std::string message_id;
};

struct UpdateKind {
  std::string session_update;
};

struct StateUpdate {
  std::string state;
  std::optional<std::string> stop_reason;
  std::optional<rpc::Error> error;
};

struct MessageUpdate {
  std::string message_id;
  rpc::Raw content;
};

struct Envelope {
  std::string jsonrpc;
  rpc::Raw id;
  rpc::Raw method;
  rpc::Raw params;
  rpc::Raw result;
  std::optional<rpc::Error> error;
};

struct InvalidRequestResponse {
  std::string_view jsonrpc = "2.0";
  rpc::Raw id{"null"};
  rpc::Error error;
};

}  // namespace mitten::acp_v2::wire

template <>
struct glz::meta<mitten::acp_v2::wire::InitializeParams> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v2::wire::Version> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v2::wire::PromptParams> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v2::wire::PromptResult> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v2::wire::UpdateKind> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v2::wire::StateUpdate> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v2::wire::MessageUpdate> : glz::camel_case {};

namespace mitten::acp_v1 {
namespace {

namespace v2 = acp_v2::wire;

std::string error_text(const rpc::Error& error) {
  return "Agent error " + std::to_string(error.code) + ": " + error.message;
}

std::optional<Message::Role> message_role(std::string_view kind) {
  if (kind == "user_message") return Message::Role::User;
  if (kind == "agent_message") return Message::Role::Agent;
  if (kind == "agent_thought") return Message::Role::Thought;
  return std::nullopt;
}

std::string text_block(const Content& block) {
  if (block.type == "text") return block.text.value_or("");
  return "[" + block.type + "]";
}

}  // namespace

void Client::start_v2() {
  status_ = "Initializing ACP v2";
  if (!request("initialize", v2::InitializeParams{})) transport_error();
}

void Client::receive_v2(std::string_view line) {
  auto envelope = rpc::read<v2::Envelope>(line);
  if (!envelope) {
    const auto position = line.find_first_not_of(" \t\r\n");
    if (position != line.npos && line[position] == '[' && !glz::validate_json(line)) {
      if (!send(v2::InvalidRequestResponse{.error = {-32600, "Invalid request"}})) transport_error();
    } else {
      report("Invalid ACP v2 JSON-RPC message.");
    }
    return;
  }

  const bool has_id = !envelope->id.str.empty();
  const bool has_result = !envelope->result.str.empty();
  const bool valid_version = envelope->jsonrpc == "2.0";
  const auto id = rpc::read<rpc::Id>(envelope->id.str);
  if (!envelope->method.str.empty()) {
    const auto method = rpc::read<std::string>(envelope->method.str);
    if (has_id && !id) {
      if (!send(v2::InvalidRequestResponse{.error = {-32600, "Invalid request ID"}})) transport_error();
    } else if (!valid_version || !method || method->empty() || has_result || envelope->error) {
      if (id) {
        respond_error(*id, -32600, "Invalid request");
      } else if (!send(v2::InvalidRequestResponse{.error = {-32600, "Invalid request"}})) {
        transport_error();
      }
    } else if (id) {
      respond_error(*id, -32601, "Method not available in the ACP v2 preview");
    } else if (*method == "session/update") {
      if (auto update = rpc::read<SessionUpdate>(envelope->params.str); update && !update->session_id.empty()) {
        if (state_ == State::CreatingSession) {
          early_updates_.add(std::move(*update));
        } else {
          on_v2_update(*update);
        }
      }
    }
    return;
  }

  if (valid_version && id && has_result != envelope->error.has_value()) {
    on_v2_response({.jsonrpc = std::move(envelope->jsonrpc),
                    .id = *id,
                    .method = {},
                    .params = {},
                    .result = std::move(envelope->result),
                    .error = std::move(envelope->error)});
  } else if (valid_version && envelope->id.str == "null" && envelope->error && !has_result) {
    report(error_text(*envelope->error));
  } else if (id && pending_ == *id) {
    disconnected("Invalid ACP v2 JSON-RPC response.");
  }
}

void Client::on_v2_response(const rpc::Incoming& message) {
  if (!pending_ || message.id != pending_) return;
  pending_.reset();

  if (state_ == State::Starting) {
    if (message.error) {
      disconnected(error_text(*message.error));
      return;
    }
    const auto version = rpc::read<v2::Version>(message.result.str);
    if (!version || version->protocol_version <= 0 || version->protocol_version > 65535) {
      disconnected("Invalid initialize response");
      return;
    }
    if (version->protocol_version == 1) {
      v1_fallback_requested_ = true;
      status_ = "Reconnecting with ACP v1";
      return;
    }
    if (version->protocol_version != 2) {
      disconnected("Agent selected unsupported ACP v" + std::to_string(version->protocol_version));
      return;
    }
    const auto result = rpc::read<v2::InitializeResult>(message.result.str);
    if (!result || result->info.name.empty() || result->info.version.empty()) {
      disconnected("Invalid ACP v2 initialize response");
      return;
    }
    agent_ = result->info.title.value_or(result->info.name);
    if (!result->capabilities || !result->capabilities->session) {
      disconnected("The agent did not advertise ACP v2 sessions.");
      return;
    }
    if (load_target_ || !options_.mcp_servers.empty() || !options_.system_prompt.empty() ||
        !options_.additional_directories.empty()) {
      disconnected("ACP v2 preview requires a new session without preset session options. Use ACP v1 for this launch.");
      return;
    }
    state_ = State::CreatingSession;
    status_ = "Creating session";
    if (!request("session/new", v2::NewSessionParams{cwd_})) transport_error();
    return;
  }

  if (state_ == State::CreatingSession) {
    if (message.error) {
      auto error = error_text(*message.error);
      if (message.error->code == -32000) error += "\nSign in with the agent directly and restart mitten.";
      disconnected(std::move(error));
      return;
    }
    const auto result = rpc::read<wire::SessionId>(message.result.str);
    if (!result || result->session_id.empty() || early_updates_.overflow) {
      disconnected(early_updates_.overflow ? "Session updates exceeded the buffer limit before session/new completed."
                                           : "Invalid session/new response");
      return;
    }
    session_id_ = result->session_id;
    refresh_v2_turn_state();
    for (const auto& update : std::exchange(early_updates_, {}).updates) on_v2_update(update);
    return;
  }

  if (message.error) {
    v2_waiting_for_work_ = false;
    if (message.error->code == -32800 && (v2_cancelling_ || v2_stop_reason_ == "cancelled")) {
      if (foreground_ == Foreground::Idle && v2_stop_reason_.empty()) v2_stop_reason_ = "cancelled";
    } else {
      auto error = error_text(*message.error);
      if (v2_pending_prompt_) error += "\nRejected prompt:\n" + *v2_pending_prompt_;
      report(std::move(error));
    }
    if (foreground_ == Foreground::Idle) v2_cancelling_ = false;
  } else if (const auto result = rpc::read<v2::PromptResult>(message.result.str);
             !result || result->message_id.empty()) {
    disconnected("Invalid session/prompt response");
    return;
  } else if (foreground_ == Foreground::Idle && !v2_waiting_for_work_) {
    v2_cancelling_ = false;
  }
  v2_pending_prompt_.reset();
  refresh_v2_turn_state();
}

bool Client::submit_v2(std::string prompt) {
  if (prompt.empty()) return false;
  if (!request("session/prompt", v2::PromptParams{session_id_, {{.text = prompt}}})) {
    report("Could not send prompt. Agent connection is closed or the message exceeds the transport limit.");
    return false;
  }
  v2_pending_prompt_ = std::move(prompt);
  v2_stop_reason_.clear();
  // The acceptance response can arrive before the first foreground state update.
  v2_waiting_for_work_ = true;
  refresh_v2_turn_state();
  return true;
}

void Client::cancel_v2() {
  if (state_ != State::Running) return;
  if (!send(rpc::Request<wire::SessionId>{.id = {}, .method = "session/cancel", .params = {session_id_}})) {
    transport_error();
    return;
  }
  v2_cancelling_ = true;
  refresh_v2_turn_state();
}

void Client::refresh_v2_turn_state() {
  if (v2_cancelling_) {
    state_ = State::Cancelling;
    status_ = "Cancelling";
  } else if (foreground_ != Foreground::Idle || v2_waiting_for_work_ || v2_pending_prompt_) {
    state_ = State::Running;
    switch (foreground_) {
      case Foreground::Idle:
        status_ = v2_pending_prompt_ ? "Submitting prompt" : "Waiting for agent";
        break;
      case Foreground::Running:
        status_ = "Running";
        break;
      case Foreground::RequiresAction:
        status_ = "Waiting for action";
        break;
      case Foreground::Unknown:
        status_ = "Agent activity unknown";
        break;
    }
  } else {
    state_ = State::Ready;
    status_ = v2_stop_reason_.empty() || v2_stop_reason_ == "end_turn" ? "Ready" : "Ready · " + v2_stop_reason_;
  }
}

void Client::on_v2_update(const SessionUpdate& update) {
  if (session_id_.empty() || update.session_id != session_id_) return;
  const auto kind = rpc::read<v2::UpdateKind>(update.update.str);
  if (!kind) return;

  if (kind->session_update == "state_update") {
    const auto state = rpc::read<v2::StateUpdate>(update.update.str);
    if (!state || state->state.empty()) return;
    if (state->state == "idle") {
      if (foreground_ != Foreground::Idle) {
        foreground_ = Foreground::Idle;
        v2_cancelling_ = false;
        v2_stop_reason_ = state->stop_reason.value_or("");
        if (v2_stop_reason_ == "error" && state->error) report(error_text(*state->error));
      }
    } else {
      foreground_ = state->state == "running"           ? Foreground::Running
                    : state->state == "requires_action" ? Foreground::RequiresAction
                                                        : Foreground::Unknown;
      v2_waiting_for_work_ = false;
    }
    refresh_v2_turn_state();
    return;
  }

  std::string_view tag = kind->session_update;
  const bool append = tag.ends_with("_chunk");
  if (append) tag.remove_suffix(std::string_view("_chunk").size());
  const auto role = message_role(tag);
  if (!role) return;
  auto message = rpc::read<v2::MessageUpdate>(update.update.str);
  if (!message || message->message_id.empty() || message->content.str.empty()) return;

  std::string text;
  if (append) {
    const auto block = rpc::read<Content>(message->content.str);
    if (!block || block->type.empty()) return;
    text = text_block(*block);
  } else if (message->content.str != "null") {
    const auto content = rpc::read<std::vector<rpc::Raw>>(message->content.str);
    if (!content) return;
    for (const auto& item : *content) {
      const auto block = rpc::read<Content>(item.str);
      if (block && !block->type.empty()) text += text_block(*block);
    }
  }
  events_.emplace_back(Message{*role, std::move(text), append, std::move(message->message_id), true});
}

}  // namespace mitten::acp_v1
