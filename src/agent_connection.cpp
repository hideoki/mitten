#include "agent_connection.hpp"

#include <algorithm>
#include <chrono>
#include <ranges>
#include <utility>

#include "acp_patch_wire.hpp"
#include "acp_wire.hpp"

#ifndef MITTEN_VERSION
#define MITTEN_VERSION "1.0.0"
#endif

namespace mitten::acp::wire {

struct ElicitationCapabilities {
  struct Form {
  } form;
  struct Url {
  } url;
};

}  // namespace mitten::acp::wire

namespace mitten::acp::wire {

// Glaze reflection needs external linkage under Clang, so wire DTOs stay out of anonymous namespaces.
// Quota fields stay raw so that one malformed item or optional value cannot reject the rest of a snapshot.
struct QuotaSnapshot {
  rpc::Raw pools;
};

struct QuotaPool {
  rpc::Raw pool_id;
  rpc::Raw label;
  rpc::Raw description;
  rpc::Raw url;
  rpc::Raw state;
  rpc::Raw meters;
};

struct QuotaMeter {
  rpc::Raw meter_id;
  rpc::Raw label;
  rpc::Raw used_percent;
  rpc::Raw used;
  rpc::Raw limit;
  rpc::Raw remaining;
  rpc::Raw unit;
  rpc::Raw window;
  rpc::Raw resets_at;
  rpc::Raw status;
};

}  // namespace mitten::acp::wire

namespace mitten::acp::wire::v1 {

inline constexpr int PROTOCOL_VERSION = 1;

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
  struct Notices {
  } notices;
  struct Compaction {
  } compaction;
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
  std::optional<rpc::Raw> options;
  std::optional<rpc::Raw> list;
  std::optional<rpc::Raw> close;
  std::optional<rpc::Raw> delete_;
  struct Resume {};
  std::optional<rpc::Raw> resume;
  std::optional<rpc::Raw> system_prompt;
  std::optional<rpc::Raw> additional_directories;
  std::optional<rpc::Raw> title;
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
  std::optional<rpc::Raw> quota;
};

struct InitializeResult {
  int protocol_version{};
  std::optional<Implementation> agent_info;
  std::optional<rpc::Raw> auth_methods;
  std::optional<AgentCapabilities> agent_capabilities;
};

}  // namespace mitten::acp::wire::v1

namespace mitten::acp::wire::v2 {

struct Empty {};

struct Implementation {
  std::string name;
  std::optional<std::string> title;
  std::string version;
};

struct InitializeParams {
  int protocol_version = 2;
  struct Capabilities {
    wire::ElicitationCapabilities elicitation;
  } capabilities;
  Implementation info{"mitten", "mitten", MITTEN_VERSION};
};

struct Version {
  int protocol_version{};
};

struct PromptCapabilities {
  std::optional<Empty> image;
};

struct SessionCapabilities {
  std::optional<rpc::Raw> options;
  std::optional<rpc::Raw> delete_;
  std::optional<rpc::Raw> prompt;
  std::optional<rpc::Raw> additional_directories;
  std::optional<rpc::Raw> system_prompt;
  std::optional<rpc::Raw> title;
};

struct InitializeResult {
  Implementation info;
  struct Capabilities {
    std::optional<SessionCapabilities> session;
    std::optional<rpc::Raw> quota;
  };
  std::optional<Capabilities> capabilities;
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

}  // namespace mitten::acp::wire::v2

template <>
struct glz::meta<mitten::acp::wire::v1::InitializeParams> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::v1::ClientSessionCapabilities> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::v1::SessionCapabilities> {
  using T = mitten::acp::wire::v1::SessionCapabilities;
  static constexpr auto value = glz::object("list", &T::list, "close", &T::close, "delete", &T::delete_, "resume",
                                            &T::resume, "systemPrompt", &T::system_prompt, "options", &T::options,
                                            "additionalDirectories", &T::additional_directories, "title", &T::title);
};
template <>
struct glz::meta<mitten::acp::wire::v1::AgentCapabilities> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::v1::InitializeResult> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::v2::InitializeParams> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::v2::Version> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::v2::SessionCapabilities> {
  using T = mitten::acp::wire::v2::SessionCapabilities;
  static constexpr auto value =
      glz::object("delete", &T::delete_, "prompt", &T::prompt, "additionalDirectories", &T::additional_directories,
                  "options", &T::options, "systemPrompt", &T::system_prompt, "title", &T::title);
};
template <>
struct glz::meta<mitten::acp::wire::QuotaMeter> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::QuotaPool> : glz::camel_case {};

namespace mitten::acp {
namespace {

// The schema reads a malformed optional field as unreported (x-deserialize-default-on-error).
template <class T>
std::optional<T> quota_field(const rpc::Raw& raw) {
  auto patch = wire::read_patch<T>(raw);
  return patch && *patch ? std::move(**patch) : std::nullopt;
}

// The schema skips invalid pool and meter items (x-deserialize-skip-invalid-items), including items without their
// required identifier or meter list. The rest keep the agent's order.
std::optional<QuotaMeter> read_quota_meter(const rpc::Raw& raw) {
  const auto meter = rpc::read<wire::QuotaMeter>(raw.str);
  if (!meter) return {};
  auto id = quota_field<std::string>(meter->meter_id);
  if (!id || id->empty()) return {};
  return QuotaMeter{.meter_id = std::move(*id),
                    .label = quota_field<std::string>(meter->label),
                    .used_percent = quota_field<double>(meter->used_percent),
                    .used = quota_field<double>(meter->used),
                    .limit = quota_field<double>(meter->limit),
                    .remaining = quota_field<double>(meter->remaining),
                    .unit = quota_field<std::string>(meter->unit),
                    .window = quota_field<std::string>(meter->window),
                    .resets_at = quota_field<std::string>(meter->resets_at),
                    .status = quota_field<std::string>(meter->status)};
}

std::optional<QuotaPool> read_quota_pool(const rpc::Raw& raw) {
  const auto pool = rpc::read<wire::QuotaPool>(raw.str);
  if (!pool) return {};
  auto id = quota_field<std::string>(pool->pool_id);
  auto meters = quota_field<std::vector<rpc::Raw>>(pool->meters);
  if (!id || id->empty() || !meters) return {};
  QuotaPool result{.pool_id = std::move(*id),
                   .label = quota_field<std::string>(pool->label),
                   .description = quota_field<std::string>(pool->description),
                   .url = quota_field<std::string>(pool->url),
                   .state = quota_field<std::string>(pool->state),
                   .meters = {}};
  for (const auto& entry : *meters) {
    if (auto meter = read_quota_meter(entry)) result.meters.push_back(std::move(*meter));
  }
  return result;
}

// A snapshot without a `pools` array is invalid as a whole.
std::optional<std::vector<QuotaPool>> read_quota_pools(std::string_view payload) {
  const auto snapshot = rpc::read<wire::QuotaSnapshot>(payload);
  if (!snapshot) return {};
  const auto entries = quota_field<std::vector<rpc::Raw>>(snapshot->pools);
  if (!entries) return {};
  std::vector<QuotaPool> pools;
  for (const auto& entry : *entries) {
    if (auto pool = read_quota_pool(entry)) pools.push_back(std::move(*pool));
  }
  return pools;
}

namespace v1 = wire::v1;
namespace v2 = wire::v2;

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

AgentConnection::AgentConnection(bool prefer_v2, AgentDeadlines deadlines)
    : deadlines_(deadlines), use_v2_(prefer_v2) {}

AgentConnection::AgentConnection(Send send, bool prefer_v2) : send_(std::move(send)), use_v2_(prefer_v2) {}

void AgentConnection::replace_transport(const AgentCommand& command, std::function<void()> notify,
                                        const std::string& log_path, ConnectionGeneration generation, EventTrace* trace) {
  generation_ = generation;
  trace_ = trace;
  reply_failure_.reset();
  transport_ = std::make_unique<StdioTransport>(AgentCommand{command.argv, command.env}, std::move(notify), log_path,
                                                generation);
}

StdioTransport::Batch AgentConnection::drain(std::size_t limit) {
  return transport_ ? transport_->drain(limit) : StdioTransport::Batch{};
}

StdioTransport::Batch AgentConnection::stop_transport() {
  if (!transport_) return {};
  transport_->stop();
  auto remaining = transport_->drain();
  transport_.reset();
  return remaining;
}

std::unique_ptr<StdioTransport> AgentConnection::release_transport() {
  if (transport_) transport_->request_stop();
  return std::move(transport_);
}

std::expected<void, std::string_view> AgentConnection::send_encoded(std::string encoded) {
  constexpr std::string_view FRAME_TOO_LARGE = "The encoded JSON message exceeds the 8 MiB transport limit.";
  if (transport_) {
    const auto sent = transport_->send(std::move(encoded));
    if (sent) return {};
    switch (sent.error()) {
      case StdioTransport::SendError::FrameTooLarge: return std::unexpected(FRAME_TOO_LARGE);
      case StdioTransport::SendError::QueueFull: return std::unexpected("The agent send queue is full.");
      case StdioTransport::SendError::Closed: break;
    }
  } else {
    if (encoded.size() > StdioTransport::MAX_FRAME_BYTES) return std::unexpected(FRAME_TOO_LARGE);
    if (send_ && send_(std::move(encoded))) return {};
  }
  return std::unexpected("The agent transport is closed.");
}

AgentConnection::Decoded AgentConnection::decode(std::string_view line) {
  if (reply_failure_) return {};
  if (use_v2_) return decode_v2(line);
  auto message = rpc::parse(line);
  if (!message) return {.diagnostic = "Invalid agent message: " + message.error()};
  if (message->method) return {.message = std::move(*message)};
  auto request = take_response(message->id);
  if (!request) return {};
  return {.message = std::move(*message), .request = std::move(request)};
}

AgentConnection::Decoded AgentConnection::decode_v2(std::string_view line) {
  auto envelope = rpc::read<v2::Envelope>(line);
  if (!envelope) {
    const auto position = line.find_first_not_of(" \t\r\n");
    if (position != line.npos && line[position] == '[' && !glz::validate_json(line)) {
      return reject_v2({}, "Invalid request");
    }
    return {.diagnostic = "Invalid ACP v2 JSON-RPC message."};
  }

  const bool has_id = !envelope->id.str.empty();
  const bool has_result = !envelope->result.str.empty();
  const bool valid_version = envelope->jsonrpc == "2.0";
  auto id = rpc::read<rpc::Id>(envelope->id.str);
  if (!envelope->method.str.empty()) {
    auto method = rpc::read<std::string>(envelope->method.str);
    if (has_id && !id) return reject_v2({}, "Invalid request ID");
    if (!valid_version || !method || method->empty() || has_result || envelope->error) {
      return reject_v2(id ? std::optional{*id} : std::nullopt, "Invalid request");
    }
    return {.message = rpc::Incoming{.jsonrpc = std::move(envelope->jsonrpc),
                                     .id = id ? std::optional{std::move(*id)} : std::nullopt,
                                     .method = std::move(*method),
                                     .params = std::move(envelope->params),
                                     .result = {},
                                     .error = {}}};
  }

  if (valid_version && id && has_result != envelope->error.has_value()) {
    auto request = take_response(*id);
    if (!request) return {};
    return {.message = rpc::Incoming{.jsonrpc = std::move(envelope->jsonrpc),
                                     .id = std::move(*id),
                                     .method = {},
                                     .params = {},
                                     .result = std::move(envelope->result),
                                     .error = std::move(envelope->error)},
            .request = std::move(request)};
  }
  if (valid_version && envelope->id.str == "null" && envelope->error && !has_result) {
    const auto& error = *envelope->error;
    return {.diagnostic = "Agent error " + std::to_string(error.code) + ": " + error.message};
  }
  if (id && pending(*id)) {
    return {.diagnostic = "Invalid ACP v2 JSON-RPC response.", .fatal = true};
  }
  return {};
}

AgentConnection::Decoded AgentConnection::reject_v2(std::optional<rpc::Id> id, std::string reason) {
  const rpc::Error error{-32600, std::move(reason)};
  if (id) {
    send_reply(rpc::ErrorResponse{.id = std::move(*id), .error = error});
  } else {
    send_reply(v2::InvalidRequestResponse{.error = error});
  }
  return {};
}

AgentConnection::Clock::time_point AgentConnection::request_deadline(std::string_view method) const {
  if (method == "session/prompt") return Clock::time_point::max();
  const bool setup = method == "session/new" || method == "session/load" || method == "session/resume" ||
                     method == "authenticate";
  return Clock::now() + (setup ? deadlines_.session_setup : deadlines_.control);
}

AgentConnection::Clock::time_point AgentConnection::next_deadline() const {
  auto deadline = Clock::time_point::max();
  for (const auto& [id, request] : pending_) deadline = std::min(deadline, request.deadline);
  return deadline;
}

std::optional<std::pair<rpc::Id, AgentConnection::PendingRpc>> AgentConnection::take_expired_request(
    Clock::time_point now) {
  const auto first = std::ranges::min_element(pending_, {}, [](const auto& item) { return item.second.deadline; });
  if (first == pending_.end() || first->second.deadline > now) return {};
  auto node = pending_.extract(first);
  return std::pair{std::move(node.key()), std::move(node.mapped())};
}

void AgentConnection::extend_deadlines(Clock::duration pause) {
  for (auto& [id, request] : pending_) {
    if (request.deadline != Clock::time_point::max()) request.deadline += pause;
  }
}

const AgentConnection::PendingRpc* AgentConnection::pending(const rpc::Id& id) const {
  const auto entry = pending_.find(id);
  return entry == pending_.end() ? nullptr : &entry->second;
}

AgentConnection::RequestStats AgentConnection::request_stats(Clock::time_point now) const {
  RequestStats stats{.count = pending_.size()};
  auto request = pending_.begin();
  for (auto& sample : stats.oldest) {
    if (request == pending_.end()) break;
    const auto& [id, pending] = *request++;
    sample = {std::get<std::int64_t>(id), diagnostic_rpc_method(pending.method),
              std::chrono::duration_cast<std::chrono::milliseconds>(now - pending.sent_at)};
  }
  return stats;
}

void AgentConnection::clear_pending(SessionHandle owner) {
  std::erase_if(pending_, [owner](const auto& entry) { return entry.second.owner == owner; });
}

std::optional<AgentConnection::PendingRpc> AgentConnection::take_response(const std::optional<rpc::Id>& id) {
  if (!id) return {};
  auto node = pending_.extract(*id);
  if (node.empty()) return {};
  return std::move(node.mapped());
}

std::optional<rpc::Id> AgentConnection::initialize(bool terminal_auth, SessionHandle owner) {
  terminal_auth_ = terminal_auth;
  pending_.clear();
  capabilities_ = {};
  auth_methods_.clear();
  quota_ = {};
  agent_.clear();
  agent_name_.clear();
  if (use_v2_) return request("initialize", v2::InitializeParams{}, owner);
  v1::InitializeParams params;
  if (terminal_auth_) params.client_capabilities.auth.emplace();
  return request("initialize", params, owner);
}

void AgentConnection::select_protocol(bool use_v2) {
  fallback_ = false;
  use_v2_ = use_v2;
}

std::expected<void, std::string> AgentConnection::negotiate(const rpc::Incoming& response) {
  if (response.error) {
    return std::unexpected("Agent error " + std::to_string(response.error->code) + ": " + response.error->message);
  }
  if (use_v2_) return negotiate_v2(response.result.str);
  auto result = rpc::read<v1::InitializeResult>(response.result.str);
  if (!result || result->protocol_version == 0) {
    return std::unexpected("Invalid initialize response");
  }
  if (result->protocol_version != v1::PROTOCOL_VERSION) {
    return std::unexpected("Agent selected unsupported ACP v" + std::to_string(result->protocol_version));
  }
  if (result->agent_info) {
    const auto& info = *result->agent_info;
    agent_ = info.title.value_or(info.name);
    agent_name_ = info.name;
  }
  auth_methods_ = read_auth_methods(result->auth_methods, terminal_auth_);
  const auto capabilities = result->agent_capabilities.value_or(v1::AgentCapabilities{});
  capabilities_.logout = false;
  if (capabilities.auth) {
    const auto auth = rpc::read<v1::AgentCapabilities::Auth>(capabilities.auth->str);
    capabilities_.logout = auth && auth->logout && rpc::read<EmptySessionResult>(auth->logout->str).has_value();
  }
  capabilities_.load = capabilities.load_session;
  capabilities_.quota = capabilities.quota && rpc::read<EmptySessionResult>(capabilities.quota->str).has_value();
  capabilities_.images = capabilities.prompt_capabilities.value_or(v1::PromptCapabilities{}).image;
  const auto& session = capabilities.session_capabilities;
  capabilities_.resume =
      session && session->resume && rpc::read<v1::SessionCapabilities::Resume>(session->resume->str).has_value();
  capabilities_.close = session && session->close && rpc::read<EmptySessionResult>(session->close->str).has_value();
  capabilities_.delete_session =
      session && session->delete_ && rpc::read<EmptySessionResult>(session->delete_->str).has_value();
  capabilities_.list = session && session->list.has_value();
  capabilities_.system_prompt =
      session && session->system_prompt && rpc::read<EmptySessionResult>(session->system_prompt->str).has_value();
  capabilities_.session_options =
      session && session->options && rpc::read<EmptySessionResult>(session->options->str).has_value();
  capabilities_.additional_directories =
      session && session->additional_directories &&
      rpc::read<EmptySessionResult>(session->additional_directories->str).has_value();
  capabilities_.set_title = session && session->title && rpc::read<EmptySessionResult>(session->title->str).has_value();
  const auto mcp = capabilities.mcp_capabilities.value_or(v1::McpCapabilities{});
  capabilities_.http_mcp = mcp.http;
  capabilities_.sse_mcp = mcp.sse;
  return {};
}

std::expected<void, std::string> AgentConnection::negotiate_v2(std::string_view payload) {
  const auto version = rpc::read<v2::Version>(payload);
  if (!version || version->protocol_version <= 0 || version->protocol_version > 65535) {
    return std::unexpected("Invalid initialize response");
  }
  if (version->protocol_version == 1) {
    fallback_ = true;
    return {};
  }
  if (version->protocol_version != 2) {
    return std::unexpected("Agent selected unsupported ACP v" + std::to_string(version->protocol_version));
  }
  const auto result = rpc::read<v2::InitializeResult>(payload);
  if (!result || result->info.name.empty() || result->info.version.empty()) {
    return std::unexpected("Invalid ACP v2 initialize response");
  }
  agent_ = result->info.title.value_or(result->info.name);
  agent_name_ = result->info.name;
  if (!result->capabilities || !result->capabilities->session) {
    return std::unexpected("The agent did not advertise ACP v2 sessions.");
  }
  capabilities_.list = true;
  capabilities_.resume = true;
  capabilities_.close = true;
  const auto& quota = result->capabilities->quota;
  capabilities_.quota = quota && rpc::read<v2::Empty>(quota->str).has_value();
  const auto& session = *result->capabilities->session;
  capabilities_.system_prompt = session.system_prompt && rpc::read<v2::Empty>(session.system_prompt->str).has_value();
  capabilities_.session_options = session.options && rpc::read<v2::Empty>(session.options->str).has_value();
  capabilities_.additional_directories =
      session.additional_directories && rpc::read<v2::Empty>(session.additional_directories->str).has_value();
  const auto& delete_capability = session.delete_;
  capabilities_.delete_session = delete_capability && rpc::read<v2::Empty>(delete_capability->str).has_value();
  capabilities_.set_title = session.title && rpc::read<v2::Empty>(session.title->str).has_value();
  if (session.prompt) {
    const auto prompt = rpc::read<v2::PromptCapabilities>(session.prompt->str);
    capabilities_.images = prompt && prompt->image.has_value();
  }
  return {};
}

std::expected<bool, std::string_view> AgentConnection::request_quota() {
  if (!capabilities_.quota) return std::unexpected("The agent does not report account quota.");
  // Every buffer on the connection shares one snapshot, so a pending read serves them all.
  if (quota_pending()) return false;
  if (auto sent = request_checked("quota/status", wire::EmptySessionResult{}, CONNECTION_OWNER); !sent) {
    return std::unexpected(sent.error());
  }
  return true;
}

bool AgentConnection::quota_pending() const {
  return std::ranges::contains(pending_ | std::views::values, "quota/status", &PendingRpc::method);
}

QuotaStatus AgentConnection::quota() const {
  auto status = quota_;
  status.requesting = quota_pending();
  return status;
}

void AgentConnection::apply_quota_response(const rpc::Incoming& response) {
  if (response.error) {
    const auto& error = *response.error;
    quota_.error = error.code == AUTH_REQUIRED ? "Sign in to the agent to see account quota."
                   : error.message.empty()     ? "Agent error " + std::to_string(error.code)
                                               : error.message;
    return;
  }
  if (!apply_quota_snapshot(response.result.str)) quota_.error = "The agent returned an invalid quota snapshot.";
}

bool AgentConnection::apply_quota_update(std::string_view params) {
  // The agent must not send updates without the capability. Clients ignore notifications they do not support.
  return capabilities_.quota && apply_quota_snapshot(params);
}

bool AgentConnection::apply_quota_snapshot(std::string_view payload) {
  auto pools = read_quota_pools(payload);
  if (!pools) return false;
  // Each snapshot replaces the previous one in receipt order, including pools and meters that disappeared.
  quota_.pools = std::move(*pools);
  quota_.received_at =
      std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
  quota_.error.reset();
  return true;
}

}  // namespace mitten::acp
