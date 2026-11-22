#include "acp_v1.hpp"

#include <algorithm>
#include <utility>

#include "acp_v1_wire.hpp"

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
  struct Url {
  } url;
};

struct ClientCapabilities {
  ClientSessionCapabilities session;
  struct Plan {
  } plan;
  ElicitationCapabilities elicitation;
  struct Auth {
    bool terminal = true;
  };
  std::optional<Auth> auth;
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
  std::optional<rpc::Raw> system_prompt;
  std::optional<rpc::Raw> additional_directories;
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
  struct Auth {
    std::optional<rpc::Raw> logout;
  };
  std::optional<rpc::Raw> auth;
};

struct InitializeResult {
  int protocol_version{};
  std::optional<Implementation> agent_info;
  std::optional<rpc::Raw> auth_methods;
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

struct SystemPrompt {
  std::string_view mode = "append";
  std::vector<Content> content;
};

struct NewSessionParams {
  std::string_view cwd;
  std::vector<McpServerParams> mcp_servers;
  std::optional<SystemPrompt> system_prompt;
  std::optional<std::vector<std::string>> additional_directories;
};

struct ReopenSessionParams {
  std::string_view session_id;
  std::string_view cwd;
  std::vector<McpServerParams> mcp_servers;
  std::optional<SystemPrompt> system_prompt;
  std::optional<std::vector<std::string>> additional_directories;
};

struct EmptySessionResult {};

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
  rpc::Raw config_id;
  std::string name;
  std::optional<std::string> description;
  std::optional<std::string> category;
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

template <class Entry>
struct ListSessionsResult {
  std::optional<std::vector<Entry>> sessions;
  std::optional<std::string> next_cursor;
};

struct AuthenticateParams {
  std::string_view method_id;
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
  static constexpr auto value = glz::object("list", &T::list, "close", &T::close, "delete", &T::delete_, "resume",
                                            &T::resume, "systemPrompt", &T::system_prompt, "additionalDirectories",
                                            &T::additional_directories);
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
template <class Entry>
struct glz::meta<mitten::acp_v1::wire::ListSessionsResult<Entry>> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::NewSessionResult> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::ConfigEntry> : glz::camel_case {};
template <class T>
struct glz::meta<mitten::acp_v1::wire::SetConfigParams<T>> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::AuthenticateParams> : glz::camel_case {};

namespace mitten::acp_v1 {
namespace {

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

std::vector<AuthMethod> read_auth_methods(const std::optional<rpc::Raw>& raw, bool terminal_auth) {
  std::vector<AuthMethod> methods;
  if (!raw) return methods;
  const auto entries = rpc::read<std::vector<rpc::Raw>>(raw->str);
  if (!entries) return methods;
  for (const auto& entry : *entries) {
    auto method = rpc::read<AuthMethod>(entry.str);
    if (!method || method->id.empty() || method->name.empty() ||
        std::ranges::contains(methods, method->id, &AuthMethod::id)) {
      continue;
    }
    if (!method->type || *method->type == "agent" || (*method->type == "terminal" && terminal_auth)) {
      methods.push_back(std::move(*method));
    }
  }
  return methods;
}

}  // namespace

using namespace wire;

Client::Client(std::string cwd, Send send, std::string resume_id, SessionOptions options, bool prefer_v2,
               std::vector<UnansweredPrompt> unanswered)
    : send_(std::move(send)),
      cwd_(std::move(cwd)),
      options_(std::move(options)),
      use_v2_(prefer_v2),
      unanswered_prompts_(std::move(unanswered)) {
  if (!resume_id.empty()) {
    load_target_ = SessionInfo{std::move(resume_id), cwd_, {}, {}};
  }
}

void Client::start(bool terminal_auth) {
  terminal_auth_ = terminal_auth;
  if (use_v2_) {
    start_v2();
    return;
  }
  InitializeParams params;
  if (terminal_auth_) params.client_capabilities.auth.emplace();
  if (!request("initialize", params)) {
    transport_error();
  }
}

void Client::start_v1_fallback() {
  if (!std::exchange(v1_fallback_requested_, false)) return;
  use_v2_ = false;
  status_ = "Initializing ACP v1";
  start(terminal_auth_);
}

std::optional<std::string> Client::reconnect_after_terminal_authentication() {
  if (!retry_session_setup_ && !session_id_.empty() && can_reopen_sessions()) {
    load_target_ = SessionInfo{session_id_, cwd_, session_metadata_.title, session_metadata_.updated_at};
  }
  if (retry_session_setup_) session_closed_ = false;
  retry_session_setup_ = false;
  session_id_.clear();
  clear_session_data();
  permissions_.clear();
  elicitations_.clear();
  accepted_urls_.clear();
  early_updates_ = {};
  auth_methods_.clear();
  agent_.clear();
  state_ = State::Starting;
  status_ = "Initializing ACP v1";
  start(terminal_auth_);
  if (session_closed_) return std::nullopt;
  return load_target_ ? load_target_->session_id : std::string{};
}

void Client::open_session() {
  if (use_v2_) {
    open_v2_session();
    return;
  }
  auto servers = wire_servers(options_.mcp_servers);
  std::optional<SystemPrompt> system_prompt;
  if (!options_.system_prompt.empty()) {
    system_prompt = SystemPrompt{.content = {Content{"text", options_.system_prompt, {}}}};
  }
  std::optional<std::vector<std::string>> directories;
  if (!options_.additional_directories.empty()) directories = options_.additional_directories;
  if (!load_target_) {
    state_ = State::CreatingSession;
    status_ = "Creating session";
    if (!request("session/new",
                 NewSessionParams{cwd_, std::move(servers), std::move(system_prompt), std::move(directories)})) {
      transport_error();
    }
    return;
  }

  state_ = State::LoadingSession;
  status_ = can_load_sessions_ ? "Loading session" : "Resuming session";
  if (!request(reopen_method(), ReopenSessionParams{load_target_->session_id, load_target_->cwd, std::move(servers),
                                                    std::move(system_prompt), std::move(directories)})) {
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

bool Client::list_recent_sessions() {
  if (state_ != State::Ready || !can_list_sessions_ || !can_reopen_sessions() || pending_recent_sessions_) return false;
  return request("session/list", ListSessionsParams{cwd_, {}}, pending_recent_sessions_);
}

std::optional<std::vector<SessionInfo>> Client::take_recent_sessions() { return std::exchange(recent_sessions_, {}); }

bool Client::set_config(std::string_view id, const ConfigValue& value) {
  if (state_ != State::Ready) {
    report("Wait until the agent is ready to change settings.");
    return false;
  }
  const auto option = std::ranges::find(config_options_, id, &ConfigOption::id);
  if (option == config_options_.end() || !std::ranges::contains(option->choices, value, &ConfigChoice::value)) {
    report("The setting '" + std::string(id) + "' or its requested value is unavailable in this session.");
    return false;
  }
  if (option->current == value) {
    return true;
  }
  auto type = use_v2_ ? std::optional<std::string_view>{"id"} : std::nullopt;
  if (std::holds_alternative<bool>(value)) type = "boolean";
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
    if (!entry || entry->name.empty() || !entry->current_value) continue;
    auto id = use_v2_ ? rpc::read<std::string>(entry->config_id.str).value_or(std::string{}) : std::move(entry->id);
    if (id.empty()) continue;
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
      config_options_.push_back({std::move(id), std::move(entry->name), std::move(entry->description),
                                 std::move(entry->category), std::move(*entry->current_value), std::move(choices)});
    }
  }
}

void Client::start_initial_settings() {
  initial_settings_ = options_.agent_settings;
  apply_initial_settings();
}

void Client::apply_initial_settings() {
  while (state_ == State::Ready && !initial_settings_.empty()) {
    const auto requested = [this](const ConfigOption& option) { return initial_settings_.contains(option.id); };
    auto option = std::ranges::find_if(config_options_, [&](const ConfigOption& candidate) {
      return (candidate.id == "model" || candidate.category == "model") && requested(candidate);
    });
    if (option == config_options_.end()) option = std::ranges::find_if(config_options_, requested);
    if (option == config_options_.end()) {
      for (const auto& [id, value] : initial_settings_) {
        report("The setting '" + id + "' is unavailable in this session.");
      }
      initial_settings_.clear();
      return;
    }
    const auto setting = initial_settings_.extract(option->id);
    set_config(setting.key(), setting.mapped());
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
  initial_settings_.clear();
  plans_.clear();
  context_usage_.reset();
  session_cost_.reset();
  foreground_ = Foreground::Idle;
  v2_stop_reason_.clear();
  v2_cancelling_ = false;
  v2_waiting_for_work_ = false;
  v2_prompts_.clear();
  activities_.clear();
  background_.reset();
  cancelling_activities_.clear();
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
  if (use_v2_ && !session_closed_ && foreground_ != Foreground::Idle) refresh_v2_turn_state();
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

bool Client::can_authenticate() const {
  return !use_v2_ && (state_ == State::AuthenticationRequired || state_ == State::Ready || state_ == State::Closed);
}

void Client::authenticate(std::string_view method) {
  if (!can_authenticate()) {
    report("Wait until the agent is idle to sign in.");
    return;
  }
  const auto found = std::ranges::find(auth_methods_, method, &AuthMethod::id);
  if (found == auth_methods_.end() || (found->type && *found->type != "agent")) {
    report("Select a listed agent authentication method, or sign in outside mitten and start it again");
    return;
  }

  authentication_was_required_ = state_ == State::AuthenticationRequired;
  state_ = State::Authenticating;
  status_ = "Authenticating";
  if (!request("authenticate", AuthenticateParams{method})) {
    transport_error();
  }
}

void Client::logout() {
  if (!can_logout_) {
    report("This agent does not support signing out through ACP.");
    return;
  }
  if (state_ != State::Ready && state_ != State::Closed) {
    report("Wait until the agent is idle to sign out.");
    return;
  }
  state_ = State::LoggingOut;
  status_ = "Signing out";
  if (!request("logout", EmptySessionResult{})) transport_error();
}

void Client::restore_idle_state() {
  state_ = session_closed_ ? State::Closed : State::Ready;
  status_ = session_closed_ ? "Session closed" : "Ready";
  if (use_v2_ && !session_closed_) refresh_v2_turn_state();
}

void Client::report_authentication_required(std::string reason) {
  state_ = State::AuthenticationRequired;
  status_ = "Authentication required";
  report(std::move(reason) + "\nUse M-x auth to list available sign-in methods.");
}

void Client::authentication_failed(std::string reason) {
  if (authentication_was_required_) {
    report_authentication_required(std::move(reason));
  } else {
    restore_idle_state();
    report(std::move(reason));
  }
}

void Client::receive(std::string_view line) {
  if (use_v2_) {
    if (!v1_fallback_requested_ && state_ != State::Failed) receive_v2(line);
    return;
  }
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

namespace {

std::optional<SessionPage> read_session_page(std::string_view payload, bool use_v2) {
  std::optional<SessionPage> page;
  if (use_v2) {
    if (auto result = rpc::read<ListSessionsResult<rpc::Raw>>(payload); result && result->sessions) {
      page.emplace(SessionPage{{}, std::move(result->next_cursor)});
      for (const auto& item : *result->sessions) {
        if (auto entry = rpc::read<SessionInfo>(item.str)) page->sessions.push_back(std::move(*entry));
      }
    }
  } else if (auto result = rpc::read<ListSessionsResult<SessionInfo>>(payload); result && result->sessions) {
    page = SessionPage{std::move(*result->sessions), std::move(result->next_cursor)};
  }
  if (page) {
    std::erase_if(page->sessions, [](const SessionInfo& entry) {
      return entry.session_id.empty() || !entry.cwd.starts_with('/') || entry.cwd.contains('\0');
    });
  }
  return page;
}

}  // namespace

bool Client::on_recent_sessions_response(const rpc::Incoming& message) {
  if (!pending_recent_sessions_ || message.id != pending_recent_sessions_) return false;
  pending_recent_sessions_.reset();
  if (!message.error) {
    if (auto page = read_session_page(message.result.str, use_v2_)) recent_sessions_ = std::move(page->sessions);
  }
  return true;
}

void Client::on_session_list_response(const rpc::Incoming& message) {
  restore_idle_state();
  if (message.error) {
    if (state_ == State::Ready) status_ = "Ready · list failed";
    report("Agent error " + std::to_string(message.error->code) + ": " + message.error->message);
    return;
  }
  session_page_ = read_session_page(message.result.str, use_v2_);
  if (!session_page_) report("Invalid session/list response");
}

void Client::on_session_end_response(const rpc::Incoming& message) {
  const bool closing = state_ == State::ClosingSession;
  const auto method = closing ? "session/close" : "session/delete";
  auto target = std::exchange(deleting_session_, {});
  const bool already_absent = message.error && message.error->code == SESSION_NOT_FOUND;
  if (message.error && !already_absent) {
    report("Agent error " + std::to_string(message.error->code) + ": " + message.error->message);
  } else if (!already_absent && !rpc::read<EmptySessionResult>(message.result.str)) {
    report("Invalid " + std::string(method) + " response");
  } else {
    if (closing || target == session_id_) {
      if (!cancel_elicitations({}, true)) return;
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
  restore_idle_state();
}

void Client::on_config_response(const rpc::Incoming& message) {
  restore_idle_state();
  if (message.error) {
    if (state_ == State::Ready) status_ = "Ready · setting failed";
    report("Agent error " + std::to_string(message.error->code) + ": " + message.error->message);
  } else if (const auto result = rpc::read<SessionConfig>(message.result.str); result && result->config_options) {
    replace_config(*result->config_options);
  } else {
    report("Invalid session/set_config_option response");
  }
  apply_initial_settings();
}

void Client::on_response(const rpc::Incoming& message) {
  if (on_recent_sessions_response(message)) return;
  if (!pending_ || message.id != pending_) {
    return;
  }
  if (!cancel_elicitations(message.id, state_ == State::Running || state_ == State::Cancelling)) {
    return;
  }
  pending_.reset();

  if (state_ == State::LoggingOut) {
    restore_idle_state();
    if (message.error) {
      report("Sign-out failed: " + message.error->message);
    } else if (!rpc::read<EmptySessionResult>(message.result.str)) {
      report("Invalid logout response");
    } else {
      report("Signed out. Use M-x auth to sign in again.");
    }
    return;
  }

  const bool in_turn = state_ == State::Running || state_ == State::Cancelling;
  if (message.error && message.error->code == AUTH_REQUIRED && state_ != State::Starting &&
      state_ != State::Authenticating) {
    if (in_turn) cancel_permissions();
    if (state_ == State::Failed) return;
    retry_session_setup_ = state_ == State::CreatingSession || state_ == State::LoadingSession;
    early_updates_ = {};
    deleting_session_.reset();
    report_authentication_required("Agent: " + message.error->message);
    return;
  }

  if (state_ == State::ClosingSession || state_ == State::DeletingSession) {
    on_session_end_response(message);
    return;
  }

  if (state_ == State::ListingSessions) {
    on_session_list_response(message);
    return;
  }
  if (state_ == State::SettingConfig) {
    on_config_response(message);
    return;
  }

  if (message.error) {
    const auto& error = *message.error;
    if (state_ == State::Cancelling && error.code == REQUEST_CANCELLED) {
      state_ = State::Ready;
      status_ = "Ready · cancelled";
      return;
    }

    if (in_turn) {
      cancel_permissions();
      if (state_ == State::Failed) {
        return;
      }
    }

    if (state_ == State::Authenticating) {
      authentication_failed("Sign-in failed: " + error.message);
    } else {
      auto description = "Agent error " + std::to_string(error.code) + ": " + error.message;
      if ((state_ == State::LoadingSession || state_ == State::CreatingSession) &&
          (!session_id_.empty() || session_closed_)) {
        session_setup_failed(std::move(description));
      } else {
        state_ = in_turn ? State::Ready : State::Failed;
        status_ = in_turn ? "Ready · prompt failed" : "Setup failed";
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
      auth_methods_ = read_auth_methods(result->auth_methods, terminal_auth_);
      const auto capabilities = result->agent_capabilities.value_or(AgentCapabilities{});
      can_logout_ = false;
      if (capabilities.auth) {
        const auto auth = rpc::read<AgentCapabilities::Auth>(capabilities.auth->str);
        can_logout_ = auth && auth->logout && rpc::read<EmptySessionResult>(auth->logout->str).has_value();
      }
      can_load_sessions_ = capabilities.load_session;
      supports_images_ = capabilities.prompt_capabilities.value_or(PromptCapabilities{}).image;
      const auto& session = capabilities.session_capabilities;
      can_resume_sessions_ =
          session && session->resume && rpc::read<SessionCapabilities::Resume>(session->resume->str).has_value();
      can_close_sessions_ = session && session->close && rpc::read<EmptySessionResult>(session->close->str).has_value();
      can_delete_sessions_ =
          session && session->delete_ && rpc::read<EmptySessionResult>(session->delete_->str).has_value();
      can_list_sessions_ = session && session->list.has_value();
      if (load_target_ && !can_reopen_sessions()) {
        state_ = State::Failed;
        status_ = "Setup failed";
        report("This agent does not support reopening sessions (loadSession or sessionCapabilities.resume).");
        return;
      }
      const auto mcp = capabilities.mcp_capabilities.value_or(McpCapabilities{});
      if (!options_.system_prompt.empty() &&
          (!session || !session->system_prompt || !rpc::read<EmptySessionResult>(session->system_prompt->str))) {
        session_setup_failed("This agent does not support preset system prompts (sessionCapabilities.systemPrompt).");
        return;
      }
      if (!options_.additional_directories.empty() &&
          (!session || !session->additional_directories ||
           !rpc::read<EmptySessionResult>(session->additional_directories->str))) {
        session_setup_failed("This agent does not support additional workspace roots "
                             "(sessionCapabilities.additionalDirectories).");
        return;
      }
      for (const auto& server : options_.mcp_servers) {
        if ((server.type == "http" && !mcp.http) || (server.type == "sse" && !mcp.sse)) {
          state_ = State::Failed;
          status_ = "Setup failed";
          report("The agent does not support the " + server.type + " transport for MCP server " + server.name + ".");
          return;
        }
      }
      if (session_closed_) {
        restore_idle_state();
      } else {
        open_session();
      }
      break;
    }
    case State::Authenticating:
      if (!rpc::read<EmptySessionResult>(message.result.str)) {
        authentication_failed("Invalid authenticate response");
      } else if (std::exchange(retry_session_setup_, false)) {
        open_session();
      } else {
        restore_idle_state();
        report("Signed in.");
      }
      break;
    case State::CreatingSession: {
      auto result = rpc::read<NewSessionResult>(message.result.str);
      if (!result || result->session_id.empty() || result->session_id == session_id_) {
        session_setup_failed("Invalid session/new response");
        return;
      }
      if (!cancel_elicitations({}, true)) return;
      if (!session_id_.empty() || session_closed_) events_.clear();
      clear_session_data();
      session_ready(std::move(result->session_id));
      if (result->config_options) replace_config(*result->config_options);
      start_initial_settings();
      break;
    }
    case State::LoadingSession: {
      const auto result = rpc::read<SessionConfig>(message.result.str);
      if (!result) {
        session_setup_failed("Invalid " + std::string(reopen_method()) + " response");
        return;
      }
      if (!cancel_elicitations({}, true)) return;
      auto target = std::exchange(load_target_, {});
      cwd_ = std::move(target->cwd);
      if (!session_id_.empty() || session_closed_) events_.clear();
      clear_session_data();
      session_metadata_ = {std::move(target->title), std::move(target->updated_at)};
      session_ready(std::move(target->session_id));
      if (result->config_options) replace_config(*result->config_options);
      break;
    }
    case State::Running:
    case State::Cancelling:
      on_prompt_response(message.result.str);
      break;
    default:
      break;
  }
}

void Client::transport_error() { disconnected("Could not send a JSON-RPC message to the agent"); }

void Client::disconnected(std::string reason) {
  for (auto& [id, prompt] : v2_prompts_) {
    auto& submission = prompt.submission;
    report("The agent may have received this prompt. Reopen the session and use M-x retry-prompt to review it:\n" +
           submission.text);
    unanswered_prompts_.push_back(std::move(submission));
  }
  v2_prompts_.clear();
  background_.reset();
  cancelling_activities_.clear();
  state_ = State::Failed;
  status_ = "Disconnected";
  pending_.reset();
  initial_settings_.clear();
  pending_recent_sessions_.reset();
  recent_sessions_.reset();
  permissions_.clear();
  elicitations_.clear();
  accepted_urls_.clear();
  early_updates_ = {};
  report(std::move(reason));
}

void Client::report(std::string text) { events_.emplace_back(Message{Message::Role::System, std::move(text)}); }

std::vector<Event> Client::take_events() { return std::exchange(events_, {}); }

}  // namespace mitten::acp_v1
