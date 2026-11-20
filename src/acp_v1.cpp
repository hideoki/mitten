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
constexpr int SESSION_NOT_FOUND = -32002;
constexpr int REQUEST_CANCELLED = -32800;

}  // namespace

namespace wire {

struct Implementation {
  std::string name;
  std::optional<std::string> title;
  std::string version;
};

struct ConfigCapabilities {
  struct Boolean {
  } boolean;
};

struct ClientSessionCapabilities {
  ConfigCapabilities config_options;
  struct Notices {} notices;
  struct Compaction {} compaction;
};

struct ElicitationCapabilities {
  struct Form {
  } form;
};

struct ClientCapabilities {
  ClientSessionCapabilities session;
  ElicitationCapabilities elicitation;
};

struct InitializeParams {
  int protocol_version = PROTOCOL_VERSION;
  ClientCapabilities client_capabilities{};
  Implementation client_info{"mitten", "mitten", MITTEN_VERSION};
};

struct SessionCapabilities {
  std::optional<rpc::Raw> list;
  std::optional<rpc::Raw> close;
  std::optional<rpc::Raw> delete_;
  struct Resume {};
  std::optional<rpc::Raw> resume;
};

struct PromptCapabilities {
  bool image = false;
};

struct McpCapabilities {
  bool http = false;
  bool sse = false;
};

struct AgentCapabilities {
  bool load_session = false;
  std::optional<SessionCapabilities> session_capabilities;
  std::optional<PromptCapabilities> prompt_capabilities;
  std::optional<McpCapabilities> mcp_capabilities;
};

struct InitializeResult {
  int protocol_version{};
  std::optional<Implementation> agent_info;
  std::vector<AuthMethod> auth_methods;
  std::optional<AgentCapabilities> agent_capabilities;
};

struct McpVariable {
  std::string_view name;
  std::string_view value;
};

struct McpServerParams {
  std::string_view name;
  std::optional<std::string_view> type{};
  std::optional<std::string_view> command{};
  std::optional<std::vector<std::string>> args{};
  std::optional<std::vector<McpVariable>> env{};
  std::optional<std::string_view> url{};
  std::optional<std::vector<McpVariable>> headers{};
};

struct NewSessionParams {
  std::string_view cwd;
  std::vector<McpServerParams> mcp_servers;
};

struct ReopenSessionParams {
  std::string_view session_id;
  std::string_view cwd;
  std::vector<McpServerParams> mcp_servers;
};

struct EmptySessionResult {};

struct SessionConfig {
  std::optional<std::vector<rpc::Raw>> config_options;
};

struct NewSessionResult {
  std::string session_id;
  std::optional<std::vector<rpc::Raw>> config_options;
};

struct SelectValue {
  std::string value;
  std::string name;
  std::optional<std::string> description;
};

struct SelectEntry {
  std::string value;
  std::string name;
  std::optional<std::string> description;
  std::vector<SelectValue> options;
};

struct ConfigEntry {
  std::string id;
  std::string name;
  std::optional<std::string> description;
  std::string type;
  std::optional<ConfigValue> current_value;
  std::vector<SelectEntry> options;
};

template <class T>
struct SetConfigParams {
  std::string_view session_id;
  std::string_view config_id;
  T value;
  std::optional<std::string_view> type;
};

struct ListSessionsParams {
  std::optional<std::string_view> cwd;
  std::optional<std::string> cursor;
};

struct ListSessionsResult {
  std::optional<std::vector<SessionInfo>> sessions;
  std::optional<std::string> next_cursor;
};

struct SessionId {
  std::string session_id;
};

struct PromptParams {
  std::string_view session_id;
  std::vector<Content> prompt;
};

struct PromptResult {
  std::string stop_reason;
};

struct AuthenticateParams {
  std::string_view method_id;
};

struct UpdateKind {
  std::string session_update;
};

struct ContentUpdate {
  Content content;
  std::optional<std::string> message_id;
};

struct SessionInfoUpdate {
  rpc::Raw title;
  rpc::Raw updated_at;
};

struct CompactionUpdate {
  std::string compaction_id;
  std::string status;
  rpc::Raw summary;
  rpc::Raw error;
};

struct CompactionSummaryChunk {
  std::string compaction_id;
  Content content;
};

struct CommandsUpdate {
  std::vector<Command> available_commands;
};

struct PlanUpdate {
  std::optional<std::vector<PlanEntry>> entries;
};

struct UsageUpdate {
  std::optional<std::uint64_t> used;
  std::optional<std::uint64_t> size;
};

struct CancelRequest {
  std::optional<rpc::Id> request_id;
};

struct PermissionOutcome {
  std::string_view outcome;
  std::optional<std::string> option_id;
};

struct PermissionResult {
  PermissionOutcome outcome;
};

struct FormRequest {
  std::string mode;
  std::string message;
  std::optional<std::string> session_id;
  std::optional<rpc::Id> request_id;
  std::optional<rpc::Raw> requested_schema;
};

struct FormAnswer {
  std::string_view action;
  std::optional<FormValues> content;
};

}  // namespace wire
}  // namespace mitten::acp_v1

template <>
struct glz::meta<mitten::acp_v1::wire::InitializeParams> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::ClientSessionCapabilities> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::SessionCapabilities> {
  using T = mitten::acp_v1::wire::SessionCapabilities;
  static constexpr auto value = glz::object("list", &T::list, "close", &T::close, "delete", &T::delete_,
                                            "resume", &T::resume);
};
template <>
struct glz::meta<mitten::acp_v1::wire::AgentCapabilities> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::InitializeResult> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::NewSessionParams> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::ReopenSessionParams> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::SessionInfo> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::ListSessionsResult> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::SessionConfig> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::NewSessionResult> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::ConfigEntry> : glz::camel_case {};
template <class T>
struct glz::meta<mitten::acp_v1::wire::SetConfigParams<T>> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::SessionId> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::PromptParams> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::PromptResult> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::AuthenticateParams> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::UpdateKind> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::ContentUpdate> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::SessionInfoUpdate> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::CompactionUpdate> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::CompactionSummaryChunk> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::CommandsUpdate> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::CancelRequest> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::PermissionOutcome> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::FormRequest> : glz::camel_case {};

namespace mitten::acp_v1 {
namespace {

bool is_active(const ToolCall& tool) {
  return !tool.status || *tool.status == "pending" || *tool.status == "in_progress";
}

std::string content_text(const Content& content) {
  if (content.type == "text") return content.text.value_or("");
  return "[" + content.type + "]" + (content.uri ? " " + *content.uri : "");
}

std::optional<std::string> text_patch(const rpc::Raw& value) {
  if (value.str.empty()) return std::nullopt;
  if (value.str == "null") return std::string{};
  if (auto text = rpc::read<std::string>(value.str)) return std::move(*text);
  return std::nullopt;
}

std::vector<wire::McpVariable> wire_variables(const NamedValues& entries) {
  std::vector<wire::McpVariable> result;
  result.reserve(entries.size());
  for (const auto& [name, value] : entries) result.push_back({name, value});
  return result;
}

std::vector<wire::McpServerParams> wire_servers(const std::vector<McpServer>& servers) {
  std::vector<wire::McpServerParams> result;
  result.reserve(servers.size());
  for (const auto& server : servers) {
    if (server.type == "stdio") {
      result.push_back(
          {.name = server.name, .command = server.command, .args = server.args, .env = wire_variables(server.env)});
    } else {
      result.push_back(
          {.name = server.name, .type = server.type, .url = server.url, .headers = wire_variables(server.headers)});
    }
  }
  return result;
}

}  // namespace

using namespace wire;

void Compaction::apply(Compaction update) {
  if (!update.status.empty()) {
    status = std::move(update.status);
    if (update.summary) summary = std::move(update.summary);
    if (update.error) error = std::move(update.error);
  } else if (update.summary) {
    if (!summary) summary.emplace();
    for (auto& block : *update.summary) summary->push_back(std::move(block));
  }
}

Client::Client(std::string cwd, Send send, std::string resume_id, std::vector<McpServer> mcp_servers)
    : send_(std::move(send)), cwd_(std::move(cwd)), mcp_servers_(std::move(mcp_servers)) {
  if (!resume_id.empty()) {
    load_target_ = SessionInfo{std::move(resume_id), cwd_, {}, {}};
  }
}

void Client::start() {
  if (!request("initialize", InitializeParams{})) {
    transport_error();
  }
}

void Client::open_session() {
  auto servers = wire_servers(mcp_servers_);
  if (!load_target_) {
    state_ = State::CreatingSession;
    status_ = "Creating session";
    if (!request("session/new", NewSessionParams{cwd_, std::move(servers)})) {
      transport_error();
    }
    return;
  }

  state_ = State::LoadingSession;
  status_ = can_load_sessions_ ? "Loading session" : "Resuming session";
  if (!request(reopen_method(), ReopenSessionParams{load_target_->session_id, load_target_->cwd, std::move(servers)})) {
    transport_error();
  }
}

std::string_view Client::reopen_method() const { return can_load_sessions_ ? "session/load" : "session/resume"; }

bool Client::list_sessions(bool all, const std::optional<std::string>& cursor) {
  if (!can_list_sessions_) {
    report("This agent does not support listing sessions.");
    return false;
  }
  if (state_ != State::Ready && state_ != State::Closed) {
    report("Wait until the agent is ready to list sessions.");
    return false;
  }
  const auto cwd = all ? std::nullopt : std::optional<std::string_view>{cwd_};
  if (!request("session/list", ListSessionsParams{cwd, cursor})) {
    transport_error();
    return false;
  }
  session_page_.reset();
  state_ = State::ListingSessions;
  status_ = "Listing sessions";
  return true;
}

std::optional<SessionPage> Client::take_session_page() { return std::exchange(session_page_, {}); }

bool Client::set_config(std::string_view id, const ConfigValue& value) {
  if (state_ != State::Ready) {
    report("Wait until the agent is ready to change settings.");
    return false;
  }
  const auto option = std::ranges::find(config_options_, id, &ConfigOption::id);
  if (option == config_options_.end() || !std::ranges::contains(option->choices, value, &ConfigChoice::value)) {
    report("The setting or value is no longer available.");
    return false;
  }
  if (option->current == value) {
    return true;
  }
  const auto type = std::holds_alternative<bool>(value) ? std::optional<std::string_view>{"boolean"} : std::nullopt;
  const bool sent = std::visit(
      [&](const auto& choice) {
        return request("session/set_config_option", SetConfigParams{session_id_, id, choice, type});
      },
      value);
  if (!sent) {
    transport_error();
    return false;
  }
  state_ = State::SettingConfig;
  status_ = "Updating settings";
  return true;
}

void Client::replace_config(const std::vector<rpc::Raw>& options) {
  config_options_.clear();
  for (const auto& raw : options) {
    auto entry = rpc::read<ConfigEntry>(raw.str);
    if (!entry || entry->id.empty() || entry->name.empty() || !entry->current_value) {
      continue;
    }
    std::vector<ConfigChoice> choices;
    if (entry->type == "boolean" && std::holds_alternative<bool>(*entry->current_value)) {
      choices = {{true, "On", {}}, {false, "Off", {}}};
    } else if (entry->type == "select" && std::holds_alternative<std::string>(*entry->current_value)) {
      for (auto& option : entry->options) {
        if (!option.value.empty()) {
          choices.push_back({std::move(option.value), std::move(option.name), std::move(option.description)});
        }
        for (auto& value : option.options) {
          if (!value.value.empty()) {
            choices.push_back({std::move(value.value), option.name + " / " + value.name, std::move(value.description)});
          }
        }
      }
    }
    if (!choices.empty()) {
      config_options_.push_back({std::move(entry->id), std::move(entry->name), std::move(entry->description),
                                 std::move(*entry->current_value), std::move(choices)});
    }
  }
}

bool Client::load_session(const SessionInfo& session) {
  if (!can_reopen_sessions()) {
    report("This agent does not support reopening sessions (loadSession or sessionCapabilities.resume).");
    return false;
  }
  if (state_ != State::Ready && state_ != State::Closed) {
    report("Wait until the agent is ready to switch sessions.");
    return false;
  }
  if (session.session_id != session_id_) {
    load_target_ = session;
    open_session();
  }
  return state_ != State::Failed;
}

bool Client::new_session() {
  if (state_ != State::Ready && state_ != State::Closed) {
    report("Wait until the agent is idle to create a session.");
    return false;
  }
  open_session();
  return state_ == State::CreatingSession;
}

bool Client::close_session() {
  if (!can_close_sessions_) {
    report("This agent does not support closing sessions.");
    return false;
  }
  if (state_ != State::Ready) {
    report(state_ == State::Closed ? "There is no open session." : "Wait until the agent is idle to close the session.");
    return false;
  }
  if (!request("session/close", SessionId{session_id_})) {
    transport_error();
    return false;
  }
  state_ = State::ClosingSession;
  status_ = "Closing session";
  return true;
}

bool Client::delete_session(std::string_view session_id) {
  if (!can_delete_sessions_ || session_id.empty() || (state_ != State::Ready && state_ != State::Closed)) return false;
  if (!request("session/delete", SessionId{std::string(session_id)})) {
    transport_error();
    return false;
  }
  deleting_session_ = session_id;
  state_ = State::DeletingSession;
  status_ = "Deleting session";
  return true;
}

std::optional<std::string> Client::take_deleted_session() { return std::exchange(deleted_session_, {}); }

void Client::clear_session_data() {
  session_metadata_ = {};
  commands_.clear();
  turn_tools_.clear();
  config_options_.clear();
  plan_.clear();
  context_usage_.reset();
}

void Client::session_setup_failed(std::string error) {
  if (session_id_.empty() && !session_closed_) {
    disconnected(std::move(error));
    return;
  }
  load_target_.reset();
  early_updates_ = {};
  status_ = session_closed_                   ? "Session closed"
            : state_ == State::CreatingSession ? "Ready · new session failed"
            : can_load_sessions_               ? "Ready · load failed"
                                               : "Ready · resume failed";
  state_ = session_closed_ ? State::Closed : State::Ready;
  report(std::move(error));
}

void Client::EarlyUpdates::add(SessionUpdate update) {
  constexpr std::size_t MAX_UPDATES = 65536;
  constexpr std::size_t MAX_BYTES = 64 * 1024 * 1024;
  if (overflow) return;
  const auto size = update.session_id.size() + update.update.str.size();
  if (updates.size() >= MAX_UPDATES || size > MAX_BYTES - bytes) {
    updates.clear();
    overflow = true;
    return;
  }
  bytes += size;
  updates.push_back(std::move(update));
}

void Client::session_ready(std::string session_id) {
  const bool replaying = state_ == State::LoadingSession && can_load_sessions_;
  session_closed_ = false;
  session_id_ = std::move(session_id);
  for (const auto& update : std::exchange(early_updates_, {}).updates) {
    on_session_update(update, replaying);
  }
  state_ = State::Ready;
  status_ = "Ready";
}

bool Client::submit(std::string prompt, std::span<const Content> attachments) {
  if (state_ != State::Ready) {
    report("Agent is not ready for a prompt");
    return false;
  }
  if (!supports_images_ && std::ranges::contains(attachments, "image", &Content::type)) {
    report("The agent does not accept image prompts.");
    return false;
  }
  PromptParams params{session_id_, {}};
  if (!prompt.empty() || attachments.empty()) {
    params.prompt.push_back(Content{"text", prompt, {}});
  }
  for (const auto& attachment : attachments) params.prompt.push_back(attachment);
  if (!request("session/prompt", params)) {
    report("Could not send prompt. Agent connection is closed or the message exceeds the transport limit.");
    return false;
  }
  turn_tools_.clear();
  state_ = State::Running;
  status_ = "Running";
  for (const auto& attachment : attachments) {
    if (!prompt.empty()) prompt += '\n';
    prompt += "[Attached: " + attachment.name.value_or(attachment.mime_type.value_or(attachment.type)) + "]";
  }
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
  cancel_forms(pending_, true);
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

const ElicitationForm* Client::form() const { return forms_.empty() ? nullptr : &forms_.front().form; }

std::optional<std::uint64_t> Client::form_sequence() const {
  return forms_.empty() ? std::nullopt : std::optional{forms_.front().sequence};
}

std::expected<void, std::string> Client::answer_form(FormAction action, FormValues values) {
  if (forms_.empty()) {
    return std::unexpected("The question has closed.");
  }
  std::optional<FormValues> content;
  if (action == FormAction::Accept) {
    if (auto valid = validate_form(forms_.front().form, values); !valid) {
      return valid;
    }
    content = std::move(values);
  }
  if (!send_form_answer(forms_.front().id, action, std::move(content))) {
    return std::unexpected("Could not send the answer to the agent.");
  }
  forms_.pop_front();
  return {};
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
  if (answer_permission(pending.id, pending.request.options[index].option_id)) {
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
  if (!cancel_forms(message.id, state_ == State::Running || state_ == State::Cancelling)) {
    return;
  }
  pending_.reset();

  if (state_ == State::ClosingSession || state_ == State::DeletingSession) {
    const bool closing = state_ == State::ClosingSession;
    const auto method = closing ? "session/close" : "session/delete";
    auto target = std::exchange(deleting_session_, {});
    const bool already_absent = message.error && message.error->code == SESSION_NOT_FOUND;
    if (message.error && !already_absent) {
      report("Agent error " + std::to_string(message.error->code) + ": " + message.error->message);
    } else if (!already_absent && !rpc::read<EmptySessionResult>(message.result.str)) {
      report("Invalid " + std::string(method) + " response");
    } else {
      if (closing || *target == session_id_) {
        if (!cancel_forms({}, true)) return;
        session_id_.clear();
        session_closed_ = true;
        events_.clear();
        clear_session_data();
      }
      if (closing) {
        report(can_list_sessions_ && can_reopen_sessions() ? "Session closed. Use M-x sessions to reopen it."
                                                           : "Session closed.");
      } else {
        deleted_session_ = std::move(target);
      }
    }
    state_ = session_closed_ ? State::Closed : State::Ready;
    status_ = session_closed_ ? "Session closed" : "Ready";
    return;
  }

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

    const bool creating_with_active_session = state_ == State::CreatingSession && !session_id_.empty();
    const bool can_authenticate = state_ != State::Starting && !creating_with_active_session &&
                                  !(session_closed_ && state_ == State::ListingSessions) && error.code == AUTH_REQUIRED;
    if (can_authenticate || state_ == State::Authenticating) {
      state_ = State::AuthenticationRequired;
      status_ = "Authentication required";
      report("Agent: " + error.message + "\nUse M-x auth to list available sign-in methods.");
    } else {
      auto description = "Agent error " + std::to_string(error.code) + ": " + error.message;
      if ((state_ == State::LoadingSession || state_ == State::CreatingSession) &&
          (!session_id_.empty() || session_closed_)) {
        session_setup_failed(std::move(description));
      } else {
        const bool listing = state_ == State::ListingSessions;
        const bool setting = state_ == State::SettingConfig;
        state_ = listing && session_closed_ ? State::Closed
                 : in_turn || listing || setting ? State::Ready : State::Failed;
        status_ = in_turn   ? "Ready · prompt failed"
                  : listing ? "Ready · list failed"
                  : setting ? "Ready · setting failed"
                            : "Setup failed";
        report(std::move(description));
      }
    }
    early_updates_ = {};
    return;
  }

  if (early_updates_.overflow) {
    session_setup_failed("Session updates exceeded the buffer limit before the agent confirmed the session.");
    return;
  }

  switch (state_) {
    case State::Starting: {
      auto result = rpc::read<InitializeResult>(message.result.str);
      if (!result || result->protocol_version == 0) {
        disconnected("Invalid initialize response");
        return;
      }
      if (result->protocol_version != PROTOCOL_VERSION) {
        disconnected("Agent selected unsupported ACP v" + std::to_string(result->protocol_version));
        return;
      }
      if (result->agent_info) {
        const auto& info = *result->agent_info;
        agent_ = info.title.value_or(info.name);
      }
      auth_methods_ = std::move(result->auth_methods);
      const auto capabilities = result->agent_capabilities.value_or(AgentCapabilities{});
      can_load_sessions_ = capabilities.load_session;
      if (capabilities.session_capabilities && capabilities.session_capabilities->resume) {
        can_resume_sessions_ = rpc::read<SessionCapabilities::Resume>(capabilities.session_capabilities->resume->str)
                                   .has_value();
      }
      supports_images_ = capabilities.prompt_capabilities.value_or(PromptCapabilities{}).image;
      if (capabilities.session_capabilities) {
        const auto& session = *capabilities.session_capabilities;
        can_close_sessions_ = session.close && rpc::read<EmptySessionResult>(session.close->str).has_value();
        can_delete_sessions_ = session.delete_ && rpc::read<EmptySessionResult>(session.delete_->str).has_value();
      }
      can_list_sessions_ = capabilities.session_capabilities && capabilities.session_capabilities->list.has_value();
      if (load_target_ && !can_reopen_sessions()) {
        state_ = State::Failed;
        status_ = "Setup failed";
        report("This agent does not support reopening sessions (loadSession or sessionCapabilities.resume).");
        return;
      }
      const auto mcp = capabilities.mcp_capabilities.value_or(McpCapabilities{});
      for (const auto& server : mcp_servers_) {
        if ((server.type == "http" && !mcp.http) || (server.type == "sse" && !mcp.sse)) {
          state_ = State::Failed;
          status_ = "Setup failed";
          report("The agent does not support the " + server.type + " transport for MCP server " + server.name + ".");
          return;
        }
      }
      open_session();
      break;
    }
    case State::Authenticating:
      if (session_id_.empty() || load_target_) {
        open_session();
      } else {
        state_ = State::Ready;
        status_ = "Ready";
      }
      break;
    case State::CreatingSession: {
      auto result = rpc::read<NewSessionResult>(message.result.str);
      if (!result || result->session_id.empty() || result->session_id == session_id_) {
        session_setup_failed("Invalid session/new response");
        return;
      }
      if (!cancel_forms({}, true)) return;
      if (!session_id_.empty() || session_closed_) events_.clear();
      clear_session_data();
      session_ready(std::move(result->session_id));
      if (result->config_options) replace_config(*result->config_options);
      break;
    }
    case State::LoadingSession: {
      const auto result = rpc::read<SessionConfig>(message.result.str);
      if (!result) {
        session_setup_failed("Invalid " + std::string(reopen_method()) + " response");
        return;
      }
      if (!cancel_forms({}, true)) return;
      auto target = std::exchange(load_target_, {});
      cwd_ = std::move(target->cwd);
      if (!session_id_.empty() || session_closed_) events_.clear();
      clear_session_data();
      session_metadata_ = {std::move(target->title), std::move(target->updated_at)};
      session_ready(std::move(target->session_id));
      if (result->config_options) replace_config(*result->config_options);
      break;
    }
    case State::ListingSessions: {
      auto result = rpc::read<ListSessionsResult>(message.result.str);
      state_ = session_closed_ ? State::Closed : State::Ready;
      status_ = session_closed_ ? "Session closed" : "Ready";
      if (!result || !result->sessions) {
        report("Invalid session/list response");
        break;
      }
      std::erase_if(*result->sessions, [](const SessionInfo& entry) {
        return entry.session_id.empty() || !entry.cwd.starts_with('/') || entry.cwd.contains('\0');
      });
      session_page_ = SessionPage{std::move(*result->sessions), std::move(result->next_cursor)};
      break;
    }
    case State::SettingConfig: {
      const auto result = rpc::read<SessionConfig>(message.result.str);
      state_ = State::Ready;
      status_ = "Ready";
      if (result && result->config_options) {
        replace_config(*result->config_options);
      } else {
        report("Invalid session/set_config_option response");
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
      if (!result || result->stop_reason.empty()) {
        status_ = "Ready · invalid prompt response";
        report("Invalid session/prompt response");
      } else if (result->stop_reason == "end_turn") {
        status_ = "Ready";
      } else {
        status_ = "Ready · " + result->stop_reason;
      }
      break;
    }
    default:
      break;
  }
}

void Client::on_request(const rpc::Id& id, std::string_view method, std::string_view params) {
  if (method == "elicitation/create") {
    on_form_request(id, params);
    return;
  }
  if (method != "session/request_permission") {
    respond_error(id, -32601, "Method not supported");
    return;
  }

  auto permission = rpc::read<PermissionRequest>(params);
  if (!permission || permission->session_id != session_id_ || session_id_.empty() ||
      permission->tool_call.tool_call_id.empty() || permission->options.empty() ||
      std::ranges::any_of(permission->options, [](const PermissionOption& option) {
        return option.option_id.empty() || option.name.empty() || option.kind.empty();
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
  update_tool(permission->tool_call);
  permission->tool_call = turn_tools_.at(permission->tool_call.tool_call_id);
  permissions_.push_back({id, ++permission_sequence_, std::move(*permission)});
}

void Client::on_form_request(const rpc::Id& id, std::string_view params) {
  auto request = rpc::read<FormRequest>(params);
  if (!request || request->mode != "form" || !request->requested_schema || request->message.empty()) {
    respond_error(id, -32602, "Expected a form elicitation request");
    return;
  }
  const bool session = request->session_id && !session_id_.empty() && *request->session_id == session_id_;
  const bool pending = request->request_id && request->request_id == pending_;
  if (state_ == State::Failed || request->session_id.has_value() == request->request_id.has_value() ||
      (!session && !pending)) {
    respond_error(id, -32602, "Invalid elicitation scope");
    return;
  }
  if (std::ranges::contains(forms_, id, &PendingForm::id)) {
    return;
  }
  if (state_ == State::Cancelling) {
    send_form_answer(id, FormAction::Cancel);
    return;
  }
  auto fields = read_form_schema(request->requested_schema->str);
  if (!fields) {
    respond_error(id, -32602, fields.error());
    return;
  }
  forms_.push_back(
      {id, ++next_form_sequence_, std::move(request->request_id), {std::move(request->message), std::move(*fields)}});
}

void Client::on_notification(std::string_view method, std::string_view params) {
  if (method == "$/cancel_request") {
    const auto cancel = rpc::read<CancelRequest>(params);
    if (!cancel || !cancel->request_id) {
      return;
    }
    const auto found = std::ranges::find(permissions_, *cancel->request_id, &PendingPermission::id);
    if (found != permissions_.end()) {
      if (answer_permission(found->id, {})) {
        permissions_.erase(found);
      } else {
        transport_error();
      }
      return;
    }
    const auto form = std::ranges::find(forms_, *cancel->request_id, &PendingForm::id);
    if (form != forms_.end() && send_form_answer(form->id, FormAction::Cancel)) {
      forms_.erase(form);
    }
    return;
  }
  if (method != "session/update") {
    return;
  }

  auto update = rpc::read<SessionUpdate>(params);
  if (!update || update->session_id.empty() || update->update.str.empty()) {
    report("Invalid session/update notification");
    return;
  }
  if ((state_ == State::CreatingSession && update->session_id != session_id_) ||
      (state_ == State::LoadingSession && update->session_id == load_target_->session_id)) {
    early_updates_.add(std::move(*update));
  } else {
    on_session_update(*update);
  }
}

void Client::on_session_update(const SessionUpdate& update, bool replaying) {
  if (session_id_.empty() || update.session_id != session_id_) {
    return;
  }

  const auto kind = rpc::read<UpdateKind>(update.update.str);
  if (!kind) {
    return;
  }
  if (kind->session_update == "available_commands_update") {
    if (auto data = rpc::read<CommandsUpdate>(update.update.str)) {
      commands_ = std::move(data->available_commands);
    }
  } else if (kind->session_update == "config_option_update") {
    if (const auto data = rpc::read<SessionConfig>(update.update.str); data && data->config_options) {
      replace_config(*data->config_options);
    }
  } else if (kind->session_update == "plan") {
    if (auto data = rpc::read<PlanUpdate>(update.update.str); data && data->entries) {
      plan_ = std::move(*data->entries);
    }
  } else if (kind->session_update == "usage_update") {
    if (const auto data = rpc::read<UsageUpdate>(update.update.str);
        data && data->used && data->size && *data->size > 0) {
      context_usage_ = ContextUsage{*data->used, *data->size};
    }
  } else if (kind->session_update == "session_info_update") {
    if (const auto data = rpc::read<SessionInfoUpdate>(update.update.str)) {
      if (auto title = text_patch(data->title)) session_metadata_.title = std::move(title);
      if (auto timestamp = text_patch(data->updated_at)) session_metadata_.updated_at = std::move(timestamp);
    }
  } else if (kind->session_update == "notice") {
    if (auto notice = rpc::read<Notice>(update.update.str);
        notice && !notice->severity.empty() && !notice->title.empty()) {
      events_.emplace_back(std::move(*notice));
    }
  } else if (kind->session_update == "compaction_update") {
    if (auto data = rpc::read<CompactionUpdate>(update.update.str);
        data && !data->compaction_id.empty() && !data->status.empty()) {
      Compaction event{std::move(data->compaction_id), std::move(data->status), {}, text_patch(data->error)};
      if (data->summary.str == "null") {
        event.summary.emplace();
      } else if (const auto blocks = rpc::read<std::vector<rpc::Raw>>(data->summary.str)) {
        event.summary.emplace();
        for (const auto& block : *blocks) {
          if (const auto content = rpc::read<Content>(block.str); content && !content->type.empty()) {
            event.summary->push_back(content_text(*content));
          }
        }
      }
      events_.emplace_back(std::move(event));
    }
  } else if (kind->session_update == "compaction_summary_chunk") {
    if (auto data = rpc::read<CompactionSummaryChunk>(update.update.str);
        data && !data->compaction_id.empty() && !data->content.type.empty()) {
      events_.emplace_back(
          Compaction{std::move(data->compaction_id), {}, std::vector{content_text(data->content)}, {}});
    }
  } else if (kind->session_update == "tool_call" || kind->session_update == "tool_call_update") {
    if (const auto data = rpc::read<ToolCall>(update.update.str); data && !data->tool_call_id.empty()) {
      update_tool(*data, kind->session_update == "tool_call");
    }
  } else if (kind->session_update == "agent_message_chunk" || kind->session_update == "agent_thought_chunk" ||
             (replaying && kind->session_update == "user_message_chunk")) {
    if (auto data = rpc::read<ContentUpdate>(update.update.str); data && !data->content.type.empty()) {
      auto role = Message::Role::Agent;
      if (kind->session_update == "agent_thought_chunk") {
        role = Message::Role::Thought;
      } else if (kind->session_update == "user_message_chunk") {
        role = Message::Role::User;
      }
      auto text = content_text(data->content);
      if (!text.empty()) {
        events_.emplace_back(Message{role, std::move(text), true, std::move(data->message_id)});
      }
    }
  }
}

void Client::update_tool(const ToolCall& update, bool initial) {
  auto [entry, inserted] = turn_tools_.try_emplace(update.tool_call_id, update);
  auto& tool = entry->second;
  if (!inserted) {
    if (update.title) tool.title = update.title;
    if (update.kind) tool.kind = update.kind;
    if (update.status) tool.status = update.status;
    if (update.locations) tool.locations = update.locations;
    if (update.content) tool.content = update.content;
    if (update.raw_input) tool.raw_input = update.raw_input;
    if (update.raw_output) tool.raw_output = update.raw_output;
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

bool Client::cancel_forms(const std::optional<rpc::Id>& request_id, bool include_session) {
  for (auto form = forms_.begin(); form != forms_.end();) {
    const bool matches = form->request_scope ? form->request_scope == request_id : include_session;
    if (!matches) {
      ++form;
    } else if (send_form_answer(form->id, FormAction::Cancel)) {
      form = forms_.erase(form);
    } else {
      return false;
    }
  }
  return true;
}

bool Client::send_form_answer(const rpc::Id& id, FormAction action, std::optional<FormValues> values) {
  const auto name = action == FormAction::Accept ? "accept" : action == FormAction::Decline ? "decline" : "cancel";
  if (send(rpc::Response<FormAnswer>{.id = id, .result = {name, std::move(values)}})) {
    return true;
  }
  transport_error();
  return false;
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
  forms_.clear();
  early_updates_ = {};
  report(std::move(reason));
}

void Client::report(std::string text) { events_.emplace_back(Message{Message::Role::System, std::move(text)}); }

std::vector<Event> Client::take_events() { return std::exchange(events_, {}); }

}  // namespace mitten::acp_v1
