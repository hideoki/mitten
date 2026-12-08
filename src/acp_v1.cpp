#include <utility>

#include "acp_session.hpp"
#include "acp_wire.hpp"

namespace mitten::acp::wire::v1 {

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
  std::optional<SystemPrompt> system_prompt;
  std::optional<std::vector<std::string>> additional_directories;
  std::optional<std::vector<InitialConfig>> config_options;
};

struct ReopenSessionParams {
  std::string_view session_id;
  std::string_view cwd;
  std::vector<McpServerParams> mcp_servers;
  std::optional<SystemPrompt> system_prompt;
  std::optional<std::vector<std::string>> additional_directories;
};

struct NewSessionResult {
  std::string session_id;
  std::optional<std::vector<rpc::Raw>> config_options;
};

}  // namespace mitten::acp::wire::v1

template <>
struct glz::meta<mitten::acp::wire::v1::NewSessionParams> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::v1::ReopenSessionParams> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::v1::NewSessionResult> : glz::camel_case {};

namespace mitten::acp {

using namespace wire;

namespace {

std::vector<v1::McpVariable> wire_variables(const NamedValues& entries) {
  std::vector<v1::McpVariable> result;
  result.reserve(entries.size());
  for (const auto& [name, value] : entries) result.push_back({name, value});
  return result;
}

std::vector<v1::McpServerParams> wire_servers(const std::vector<McpServer>& servers) {
  std::vector<v1::McpServerParams> result;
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

void Session::open_v1_session() {
  auto servers = wire_servers(options_.mcp_servers);
  auto system_prompt = wire::system_prompt(options_.system_prompt);
  auto directories = wire_workspace_roots();
  if (!load_target_) {
    state_ = State::CreatingSession;
    status_ = "Creating session";
    if (!request("session/new", v1::NewSessionParams{cwd_, std::move(servers), std::move(system_prompt),
                                                     std::move(directories), initial_config_})) {
      transport_error();
    }
    return;
  }

  state_ = State::LoadingSession;
  status_ = connection_->capabilities().load ? "Loading session" : "Resuming session";
  if (!request(reopen_method(), v1::ReopenSessionParams{load_target_->session_id, load_target_->cwd, std::move(servers),
                                                        std::move(system_prompt), std::move(directories)})) {
    transport_error();
  }
}

void Session::on_create_success(const rpc::Incoming& message) {
  auto result = rpc::read<v1::NewSessionResult>(message.result.str);
  if (!result || result->session_id.empty() || result->session_id == session_id_) {
    session_setup_failed("Invalid session/new response");
    return;
  }
  if (!cancel_elicitations({}, true)) return;
  if (!session_id_.empty() || session_closed_) clear_transcript();
  clear_session_data();
  session_ready(std::move(result->session_id));
  if (result->config_options) replace_config(*result->config_options);
  start_initial_settings();
}

void Session::on_load_success(const rpc::Incoming& message) {
  const auto result = rpc::read<SessionConfig>(message.result.str);
  if (!result) {
    session_setup_failed("Invalid " + std::string(reopen_method()) + " response");
    return;
  }
  if (!session_id_.empty() && !restoring_ && !cancel_elicitations({}, true)) return;
  auto target = std::exchange(load_target_, {});
  cwd_ = std::move(target->cwd);
  options_.additional_directories = std::move(target->additional_directories).value_or(std::vector<std::string>{});
  if ((!session_id_.empty() || session_closed_) && (!restoring_ || connection_->capabilities().load)) {
    clear_transcript();
  }
  clear_session_data(restoring_);
  awaiting_first_prompt_ = false;
  session_metadata_ = {std::move(target->title), std::move(target->updated_at)};
  session_ready(std::move(target->session_id));
  if (result->config_options) replace_config(*result->config_options);
}

void Session::on_response(const rpc::Incoming& message) {
  if (on_session_list_response(message) || on_set_title_response(message)) return;
  if (!pending_ || message.id != pending_) {
    return;
  }
  const bool in_turn = state_ == State::Running || state_ == State::Cancelling;
  if (in_turn) {
    finish_turn_timing();
    v1_prompt_.reset();
  }
  if (!cancel_elicitations(message.id, in_turn)) {
    return;
  }
  pending_.reset();

  if (state_ == State::Starting && !message.error) {
    if (finish_negotiation(message)) {
      if (session_closed_) {
        restore_idle_state();
      } else {
        open_session();
      }
    }
    return;
  }

  if (state_ == State::LoggingOut) {
    on_logout_response(message);
    return;
  }

  if (message.error && message.error->code == AUTH_REQUIRED && state_ != State::Starting &&
      state_ != State::Authenticating) {
    const bool retry_open = opening();
    if ((in_turn && !cancel_permissions()) || (retry_open && !cancel_open_interactions())) return;
    retry_session_setup_ = retry_open;
    early_updates_ = {};
    deleting_session_.reset();
    report_authentication_required("Agent: " + message.error->message);
    return;
  }

  if (state_ == State::ClosingSession || state_ == State::DeletingSession) {
    on_session_end_response(message);
    return;
  }

  if (state_ == State::SettingConfig) {
    on_config_response(message);
    return;
  }

  if (message.error) {
    const auto& error = *message.error;
    if (state_ == State::Cancelling && error.code == REQUEST_CANCELLED) {
      set_turn_ready();
      status_ = "Ready · cancelled";
      return;
    }

    if (in_turn && !cancel_permissions()) return;

    if (state_ == State::Authenticating) {
      authentication_failed("Sign-in failed: " + error.message);
    } else {
      auto description = "Agent error " + std::to_string(error.code) + ": " + error.message;
      if (opening()) {
        if (restoring_) {
          session_setup_failed(std::move(description));
        } else {
          reject_open(std::move(description));
        }
      } else {
        if (in_turn) {
          set_turn_ready();
        } else {
          state_ = State::Failed;
        }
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
    case State::CreatingSession:
      on_create_success(message);
      break;
    case State::LoadingSession:
      on_load_success(message);
      break;
    case State::Running:
    case State::Cancelling:
      on_prompt_response(message.result.str);
      break;
    default:
      break;
  }
}

}  // namespace mitten::acp
