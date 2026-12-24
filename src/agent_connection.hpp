#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "acp_types.hpp"
#include "agent_config.hpp"
#include "connection_stats.hpp"
#include "event_trace.hpp"
#include "json_rpc.hpp"
#include "session_types.hpp"
#include "stdio_transport.hpp"

namespace mitten::acp {

class AgentConnection {
public:
  using Clock = std::chrono::steady_clock;
  using Send = std::function<bool(std::string)>;

  struct Capabilities {
    bool load = false;
    bool resume = false;
    bool list = false;
    bool close = false;
    bool delete_session = false;
    bool set_title = false;
    bool logout = false;
    bool images = false;
    bool system_prompt = false;
    bool session_options = false;
    bool additional_directories = false;
    bool http_mcp = false;
    bool sse_mcp = false;
    bool quota = false;
  };

  explicit AgentConnection(bool prefer_v2 = false, AgentDeadlines deadlines = {});
  AgentConnection(Send send, bool prefer_v2 = false);
  void replace_transport(const AgentCommand& command, std::function<void()> notify, const std::string& log_path,
                         ConnectionGeneration generation, EventTrace* trace = nullptr);
  StdioTransport::Batch drain(std::size_t limit);
  StdioTransport::Batch stop_transport();
  // Requests a stop without waiting for the worker and discards undelivered frames. The caller owns the join.
  std::unique_ptr<StdioTransport> release_transport();

  template <class T>
  std::expected<void, std::string_view> send(const T& message) {
    if (reply_failure_) return std::unexpected(*reply_failure_);
    auto encoded = glz::write_json(message);
    if (!encoded) return std::unexpected("Could not encode the JSON message.");
    return send_encoded(std::move(*encoded));
  }

  template <class T>
  bool send_reply(const T& message) {
    // A rejected reply cannot leave the agent waiting on a live generation.
    const auto sent = send(message);
    if (!sent) reply_failure_ = sent.error();
    return sent.has_value();
  }

  std::optional<std::string_view> reply_failure() const { return reply_failure_; }

  template <class Params>
  std::expected<rpc::Id, std::string_view> request_checked(std::string_view method, const Params& params,
                                                          SessionHandle owner) {
    const auto id = ++next_id_;
    const auto sent = send(rpc::Request<Params>{.id = id, .method = method, .params = params});
    if (trace_) {
      trace_->record(sent ? EventTrace::Kind::RpcSent : EventTrace::Kind::RpcSendFailed, owner, generation_, id, method);
    }
    if (!sent) return std::unexpected(sent.error());
    pending_.emplace(id, PendingRpc{owner, std::string(method), request_deadline(method), Clock::now()});
    return rpc::Id{id};
  }

  template <class Params>
  std::optional<rpc::Id> request(std::string_view method, const Params& params, SessionHandle owner) {
    auto result = request_checked(method, params, owner);
    return result ? std::optional{*result} : std::nullopt;
  }

  struct PendingRpc {
    SessionHandle owner;
    std::string method;
    Clock::time_point deadline;
    Clock::time_point sent_at;
  };

  using RequestSample = RpcRequestSample;
  using RequestStats = RpcRequestStats;

  RequestStats request_stats(Clock::time_point now) const;
  std::optional<StdioTransport::QueueStats> try_queue_stats() {
    return transport_ ? transport_->try_queue_stats() : std::nullopt;
  }

  Clock::time_point next_deadline() const;
  std::optional<std::pair<rpc::Id, PendingRpc>> take_expired_request(Clock::time_point now);
  void extend_deadlines(Clock::duration pause);

  struct Decoded {
    std::optional<rpc::Incoming> message{};
    std::optional<PendingRpc> request{};
    std::string diagnostic{};
    bool fatal = false;
  };
  Decoded decode(std::string_view line);

  const PendingRpc* pending(const rpc::Id& id) const;
  void clear_pending(SessionHandle owner);
  void clear_pending() { pending_.clear(); }
  void reassign_pending(SessionHandle from, SessionHandle to) {
    for (auto& [id, request] : pending_) {
      if (request.owner == from) request.owner = to;
    }
  }
  void forget_request(const rpc::Id& id) { pending_.erase(id); }
  std::optional<rpc::Id> initialize(bool terminal_auth, SessionHandle owner);
  std::expected<void, std::string> negotiate(const rpc::Incoming& response);
  bool needs_v1_fallback() const { return fallback_; }
  bool use_v2() const { return use_v2_; }
  void select_protocol(bool use_v2);
  bool terminal_auth() const { return terminal_auth_; }
  const Capabilities& capabilities() const { return capabilities_; }
  const std::vector<AuthMethod>& auth_methods() const { return auth_methods_; }
  // Sends quota/status unless a read is already pending. Returns whether it sent a request. The connection owns the
  // read, so closing the buffer that asked does not cancel it for the others.
  std::expected<bool, std::string_view> request_quota();
  void apply_quota_response(const rpc::Incoming& response);
  // Applies a quota/status_update notification. Returns whether it replaced the snapshot.
  bool apply_quota_update(std::string_view params);
  QuotaStatus quota() const;
  std::string_view agent() const { return agent_; }
  const std::string& agent_name() const { return agent_name_; }

private:
  std::expected<void, std::string_view> send_encoded(std::string encoded);
  Decoded decode_v2(std::string_view line);
  Decoded reject_v2(std::optional<rpc::Id> id, std::string reason);
  std::optional<PendingRpc> take_response(const std::optional<rpc::Id>& id);
  std::expected<void, std::string> negotiate_v2(std::string_view payload);
  bool apply_quota_snapshot(std::string_view payload);
  bool quota_pending() const;

  Clock::time_point request_deadline(std::string_view method) const;

  const AgentDeadlines deadlines_;
  Send send_;
  bool use_v2_ = false;
  bool fallback_ = false;
  bool terminal_auth_ = false;
  std::string agent_;
  std::string agent_name_;
  Capabilities capabilities_;
  std::vector<AuthMethod> auth_methods_;
  QuotaStatus quota_;  // `requesting` is derived from the pending requests.
  std::int64_t next_id_ = 0;
  ConnectionGeneration generation_ = 0;
  EventTrace* trace_ = nullptr;
  std::map<rpc::Id, PendingRpc> pending_;
  std::optional<std::string_view> reply_failure_;
  std::unique_ptr<StdioTransport> transport_;
};

}  // namespace mitten::acp
