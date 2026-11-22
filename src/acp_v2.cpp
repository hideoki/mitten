#include <algorithm>
#include <atomic>
#include <format>
#include <random>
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

struct PromptCapabilities {
  std::optional<Empty> image;
};

struct SessionCapabilities {
  std::optional<rpc::Raw> delete_;
  std::optional<rpc::Raw> prompt;
};

struct InitializeResult {
  Implementation info;
  struct Capabilities {
    std::optional<SessionCapabilities> session;
  };
  std::optional<Capabilities> capabilities;
};

struct NewSessionParams {
  std::string_view cwd;
};

struct ResumeSessionParams {
  std::string_view session_id;
  std::string_view cwd;
  struct ReplayFrom {
    std::string_view type = "start";
  } replay_from{};
};

struct SessionSetupResult {
  std::string session_id;
  rpc::Raw config_options;
  rpc::Raw available_commands;
};

struct CommandsUpdate {
  std::vector<rpc::Raw> available_commands;
};

struct CommandEntry {
  std::string type;
  std::string name;
  std::string description;
  std::optional<acp_v1::CommandInput> input;
};

struct PromptResult {
  std::string message_id;
};

struct PromptParams {
  std::string_view session_id;
  std::span<const acp_v1::Content> prompt;
  std::string_view idempotency_key;
};

struct UpdateKind {
  std::string session_update;
};

struct StateUpdate {
  std::string state;
  std::optional<std::string> stop_reason;
  std::optional<rpc::Error> error;
  rpc::Raw background;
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
struct glz::meta<mitten::acp_v2::wire::SessionCapabilities> {
  using T = mitten::acp_v2::wire::SessionCapabilities;
  static constexpr auto value = glz::object("delete", &T::delete_, "prompt", &T::prompt);
};
template <>
struct glz::meta<mitten::acp_v2::wire::ResumeSessionParams> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v2::wire::SessionSetupResult> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v2::wire::CommandsUpdate> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v2::wire::PromptResult> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v2::wire::PromptParams> : glz::camel_case {};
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

std::string prompt_key(std::uint64_t number) {
  static const auto process_prefix = [] {
    std::random_device random;
    return std::format("mitten-{:08x}{:08x}{:08x}{:08x}", random(), random(), random(), random());
  }();
  return process_prefix + "-" + std::to_string(number);
}

std::optional<Message::Role> message_role(std::string_view kind) {
  if (kind == "user_message") return Message::Role::User;
  if (kind == "agent_message") return Message::Role::Agent;
  if (kind == "agent_thought") return Message::Role::Thought;
  return std::nullopt;
}

std::string text_block(const Content& block) {
  if (block.type == "text") return block.text.value_or("");
  return "[" + block.type + "]" + (block.name ? " " + *block.name : "");
}

std::optional<std::size_t> replay_boundary(const std::vector<SessionUpdate>& updates, std::string_view session_id) {
  std::optional<std::size_t> boundary;
  bool received_state = false;
  for (std::size_t index = 0; index < updates.size(); ++index) {
    const auto& update = updates[index];
    if (update.session_id != session_id) continue;
    const auto kind = rpc::read<v2::UpdateKind>(update.update.str);
    if (!kind) continue;
    if (kind->session_update == "replay_complete") {
      if (boundary) return {};
      boundary = index;
    } else if (boundary && kind->session_update == "state_update") {
      const auto state = rpc::read<v2::StateUpdate>(update.update.str);
      received_state |= state && !state->state.empty();
    }
  }
  return received_state ? boundary : std::nullopt;
}

}  // namespace

void Client::start_v2() {
  status_ = "Initializing ACP v2";
  if (!request("initialize", v2::InitializeParams{})) transport_error();
}

void Client::open_v2_session() {
  if (load_target_) {
    state_ = State::LoadingSession;
    status_ = "Resuming session";
    if (!request("session/resume", v2::ResumeSessionParams{load_target_->session_id, load_target_->cwd})) {
      transport_error();
    }
  } else {
    state_ = State::CreatingSession;
    status_ = "Creating session";
    if (!request("session/new", v2::NewSessionParams{cwd_})) transport_error();
  }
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
        const bool creating = state_ == State::CreatingSession && update->session_id != session_id_;
        const bool resuming = state_ == State::LoadingSession && update->session_id == load_target_->session_id;
        if (creating || resuming) {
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
  } else if (id && (pending_ == *id || v2_prompts_.contains(*id) || cancelling_activities_.contains(*id))) {
    disconnected("Invalid ACP v2 JSON-RPC response.");
  }
}

void Client::on_v2_response(const rpc::Incoming& message) {
  if (on_recent_sessions_response(message) || on_v2_prompt_response(message) || on_v2_activity_response(message)) {
    return;
  }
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
    v2_agent_name_ = result->info.name;
    if (!result->capabilities || !result->capabilities->session) {
      disconnected("The agent did not advertise ACP v2 sessions.");
      return;
    }
    if (!options_.mcp_servers.empty() || !options_.system_prompt.empty() || !options_.additional_directories.empty()) {
      disconnected("Use ACP v1 for preset MCP servers, system prompts, or additional workspace roots.");
      return;
    }
    can_list_sessions_ = true;
    can_resume_sessions_ = true;
    can_close_sessions_ = true;
    const auto& session = *result->capabilities->session;
    const auto& delete_capability = session.delete_;
    can_delete_sessions_ = delete_capability && rpc::read<v2::Empty>(delete_capability->str).has_value();
    if (session.prompt) {
      const auto prompt = rpc::read<v2::PromptCapabilities>(session.prompt->str);
      supports_images_ = prompt && prompt->image.has_value();
    }
    open_v2_session();
    return;
  }

  if (state_ == State::CreatingSession || state_ == State::LoadingSession) {
    on_v2_session_setup(message);
    return;
  }
  if (state_ == State::ListingSessions) {
    on_session_list_response(message);
    return;
  }
  if (state_ == State::ClosingSession || state_ == State::DeletingSession) {
    on_session_end_response(message);
    return;
  }
  if (state_ == State::SettingConfig) {
    on_config_response(message);
  }
}

bool Client::on_v2_prompt_response(const rpc::Incoming& message) {
  if (!message.id) return false;
  const auto pending = v2_prompts_.find(*message.id);
  if (pending == v2_prompts_.end()) return false;
  const auto& prompt = pending->second;

  if (message.error) {
    if (message.error->code == -32800 && prompt.cancel_requested) {
      if (foreground_ == Foreground::Idle && v2_stop_reason_.empty()) v2_stop_reason_ = "cancelled";
    } else {
      report(error_text(*message.error) + "\nRejected prompt:\n" + prompt.submission.text);
    }
  } else if (const auto result = rpc::read<v2::PromptResult>(message.result.str);
             !result || result->message_id.empty()) {
    disconnected("Invalid session/prompt response");
    return true;
  } else if (prompt.awaiting_activity && !prompt.cancel_requested) {
    v2_waiting_for_work_ = true;
  }
  v2_prompts_.erase(pending);
  if (v2_cancelling_ && foreground_ == Foreground::Idle &&
      std::ranges::none_of(v2_prompts_, [](const auto& entry) { return entry.second.cancel_requested; })) {
    v2_cancelling_ = false;
  }
  refresh_v2_turn_state();
  return true;
}

void Client::on_v2_session_setup(const rpc::Incoming& message) {
  if (message.error) {
    auto error = error_text(*message.error);
    if (message.error->code == -32000) error += "\nSign in with the agent directly and restart mitten.";
    session_setup_failed(std::move(error));
    return;
  }
  if (early_updates_.overflow) {
    session_setup_failed("Session updates exceeded the buffer limit during session setup.");
    return;
  }

  const bool creating = !load_target_;
  std::string session_id;
  std::size_t boundary = 0;
  const auto result = rpc::read<v2::SessionSetupResult>(message.result.str);
  if (!result) {
    session_setup_failed(load_target_ ? "Invalid session/resume response" : "Invalid session/new response");
    return;
  }
  if (load_target_) {
    const auto replay = replay_boundary(early_updates_.updates, load_target_->session_id);
    if (!replay) {
      session_setup_failed("Incomplete session/resume replay or state snapshot.");
      return;
    }
    boundary = *replay;
    session_id = load_target_->session_id;
  } else {
    if (result->session_id.empty() || result->session_id == session_id_) {
      session_setup_failed("Invalid session/new response");
      return;
    }
    session_id = result->session_id;
  }

  if (!session_id_.empty() || session_closed_) events_.clear();
  clear_session_data();
  if (auto target = std::exchange(load_target_, {})) {
    cwd_ = std::move(target->cwd);
    session_metadata_ = {std::move(target->title), std::move(target->updated_at)};
  }
  session_id_ = std::move(session_id);
  session_closed_ = false;
  restore_idle_state();
  const auto updates = std::exchange(early_updates_, {});
  for (std::size_t index = 0; index < updates.updates.size(); ++index) {
    on_v2_update(updates.updates[index], index < boundary);
  }
  if (const auto config = rpc::read<std::vector<rpc::Raw>>(result->config_options.str)) replace_config(*config);
  replace_v2_commands(
      rpc::read<std::vector<rpc::Raw>>(result->available_commands.str).value_or(std::vector<rpc::Raw>{}));
  if (creating) start_initial_settings();
}

void Client::replace_v2_commands(const std::vector<rpc::Raw>& commands) {
  commands_.clear();
  for (const auto& item : commands) {
    auto command = rpc::read<v2::CommandEntry>(item.str);
    if (command && command->type == "command" && !command->name.empty()) {
      commands_.push_back({std::move(command->name), std::move(command->description), std::move(command->input)});
    }
  }
}

std::optional<rpc::Id> Client::send_v2_prompt(const UnansweredPrompt& prompt) {
  std::optional<rpc::Id> pending;
  if (!request("session/prompt", v2::PromptParams{session_id_, prompt.content, prompt.key}, pending)) {
    report("Could not send prompt. Agent connection is closed or the message exceeds the transport limit.");
  }
  return pending;
}

bool Client::submit_v2(std::vector<Content> content, std::string text) {
  static std::atomic<std::uint64_t> sequence{0};
  const auto number = ++sequence;
  UnansweredPrompt submission{number, session_id_, cwd_, v2_agent_name_, prompt_key(number), std::move(text),
                              std::move(content)};
  auto pending = send_v2_prompt(submission);
  if (!pending) return false;
  track_v2_prompt(std::move(*pending), std::move(submission), false);
  return true;
}

std::vector<UnansweredPrompt> Client::take_unanswered_prompts() {
  return std::exchange(unanswered_prompts_, {});
}

bool Client::retry_prompt(std::uint64_t number) {
  if (!use_v2_ || !can_submit()) {
    report("Reopen the original ACP v2 session before retrying the prompt.");
    return false;
  }
  const auto submission = std::ranges::find(unanswered_prompts_, number, &UnansweredPrompt::number);
  if (submission == unanswered_prompts_.end()) {
    report("No unanswered prompt has that number. Use M-x retry-prompt to review the list.");
    return false;
  }
  if (submission->agent_name != v2_agent_name_ || submission->session_id != session_id_ || submission->cwd != cwd_) {
    report("Reopen the original ACP v2 session before retrying the prompt.");
    return false;
  }
  if (!supports_images_ && std::ranges::contains(submission->content, "image", &Content::type)) {
    report("The reconnected agent does not accept the original image attachment.");
    return false;
  }
  auto pending = send_v2_prompt(*submission);
  if (!pending) return false;
  track_v2_prompt(std::move(*pending), std::move(*submission), true);
  unanswered_prompts_.erase(submission);
  return true;
}

void Client::track_v2_prompt(rpc::Id id, UnansweredPrompt prompt, bool retrying) {
  const bool idle = foreground_ == Foreground::Idle;
  // An accepted prompt sent while idle can precede the first foreground update.
  // An acknowledged retry can refer to a previous insertion and start no work.
  v2_prompts_.emplace(std::move(id), PendingPrompt{std::move(prompt), idle && !retrying});
  if (idle && !v2_cancelling_) v2_stop_reason_.clear();
  refresh_v2_turn_state();
}

void Client::cancel_v2() {
  const bool new_input = v2_waiting_for_work_ || std::ranges::any_of(v2_prompts_, [](const auto& entry) {
                           return !entry.second.cancel_requested;
                         });
  if (state_ != State::Running && !(state_ == State::Cancelling && new_input)) return;
  if (!send(rpc::Request<wire::SessionId>{.id = {}, .method = "session/cancel", .params = {session_id_}})) {
    transport_error();
    return;
  }
  for (auto& [id, prompt] : v2_prompts_) prompt.cancel_requested = true;
  v2_waiting_for_work_ = false;
  v2_cancelling_ = foreground_ != Foreground::Idle || !v2_prompts_.empty();
  refresh_v2_turn_state();
}

void Client::refresh_v2_turn_state() {
  if (v2_cancelling_) {
    state_ = State::Cancelling;
    status_ = "Cancelling";
  } else if (foreground_ != Foreground::Idle || v2_waiting_for_work_ || !v2_prompts_.empty()) {
    state_ = State::Running;
    switch (foreground_) {
      case Foreground::Idle:
        status_ = v2_prompts_.empty() ? "Waiting for agent" : "Submitting prompt";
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

void Client::on_v2_update(const SessionUpdate& update, bool replaying) {
  if (session_id_.empty()) return;
  const auto kind = rpc::read<v2::UpdateKind>(update.update.str);
  if (!kind) return;
  if (update.session_id != session_id_) {
    if (!replaying && kind->session_update == "state_update") {
      on_v2_subagent_state(update.session_id, update.update.str);
    }
    return;
  }

  if (kind->session_update == "available_commands_update") {
    if (const auto commands = rpc::read<v2::CommandsUpdate>(update.update.str)) {
      replace_v2_commands(commands->available_commands);
    }
    return;
  }
  if (kind->session_update == "tool_call_update" || kind->session_update == "tool_call_content_chunk") {
    on_v2_tool_update(kind->session_update, update.update.str);
    return;
  }
  if (kind->session_update == "terminal_update" || kind->session_update == "terminal_output_chunk") {
    on_v2_terminal_update(kind->session_update, update.update.str);
    return;
  }
  if (kind->session_update == "subagent_update") {
    on_v2_subagent_update(update.update.str, replaying);
    return;
  }
  constexpr std::string_view shared_updates[] = {
      "config_option_update", "session_info_update", "usage_update",      "notice",
      "plan_update",          "plan_removed",        "compaction_update", "compaction_summary_chunk"};
  if (std::ranges::contains(shared_updates, kind->session_update)) {
    on_session_update(update);
    return;
  }

  if (kind->session_update == "state_update") {
    if (replaying) return;
    const auto state = rpc::read<v2::StateUpdate>(update.update.str);
    if (!state || state->state.empty()) return;
    on_v2_background(state->background);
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
      for (auto& [id, prompt] : v2_prompts_) prompt.awaiting_activity = false;
    }
    if (state_ == State::Ready || state_ == State::Running || state_ == State::Cancelling) {
      refresh_v2_turn_state();
      apply_initial_settings();
    }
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
