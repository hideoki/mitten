#pragma once

#include <array>
#include <chrono>
#include <map>

#include "acp_types.hpp"
#include "event_trace.hpp"
#include "stdio_transport.hpp"

namespace mitten {

using SessionHandle = std::uint64_t;
using ConnectionGeneration = std::uint64_t;

std::string_view diagnostic_rpc_method(std::string_view method);

struct AgentDeadlines {
  std::chrono::milliseconds control{30'000};
  std::chrono::milliseconds session_setup{120'000};
  std::chrono::milliseconds cancellation{10'000};
};

}  // namespace mitten

namespace mitten::acp_v1 {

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
    bool logout = false;
    bool images = false;
    bool system_prompt = false;
    bool additional_directories = false;
    bool http_mcp = false;
    bool sse_mcp = false;
  };

  explicit AgentConnection(bool prefer_v2 = false, AgentDeadlines deadlines = {});
  AgentConnection(Send send, bool prefer_v2 = false);
  void replace_transport(const AgentCommand& command, std::function<void()> notify, const std::string& log_path,
                         ConnectionGeneration generation, EventTrace* trace = nullptr);
  StdioTransport::Batch drain(std::size_t limit);
  StdioTransport::Batch stop_transport();

  template <class T>
  bool send(const T& message) {
    return send_checked(message).has_value();
  }

  template <class Params>
  std::expected<rpc::Id, std::string_view> request_checked(std::string_view method, const Params& params,
                                                          SessionHandle owner) {
    const auto id = ++next_id_;
    auto sent = send_checked(rpc::Request<Params>{.id = id, .method = method, .params = params});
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

  struct RequestSample {
    std::int64_t id = 0;
    std::string_view method;
    std::chrono::milliseconds age{};
  };

  struct RequestStats {
    std::size_t count = 0;
    std::array<RequestSample, 4> oldest{};
  };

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
  void clear_pending(SessionHandle owner, const std::optional<rpc::Id>& keep_request = {});
  void forget_request(const rpc::Id& id) { pending_.erase(id); }
  std::optional<rpc::Id> initialize(bool terminal_auth, SessionHandle owner);
  std::expected<void, std::string> negotiate(const rpc::Incoming& response);
  bool needs_v1_fallback() const { return fallback_; }
  bool use_v2() const { return use_v2_; }
  void select_protocol(bool use_v2);
  bool terminal_auth() const { return terminal_auth_; }
  const Capabilities& capabilities() const { return capabilities_; }
  const std::vector<AuthMethod>& auth_methods() const { return auth_methods_; }
  std::string_view agent() const { return agent_; }
  const std::string& agent_name() const { return agent_name_; }

private:
  template <class T>
  std::expected<void, std::string_view> send_checked(const T& message) {
    auto encoded = glz::write_json(message);
    if (!encoded) return std::unexpected("Could not encode the JSON message.");
    if (encoded->size() > StdioTransport::MAX_FRAME_BYTES) {
      return std::unexpected("The encoded JSON message exceeds the 8 MiB transport limit.");
    }
    const bool sent = transport_ ? transport_->send(std::move(*encoded)) : send_ && send_(std::move(*encoded));
    if (!sent) return std::unexpected("The connection is closed or the send queue is full.");
    return {};
  }

  Decoded decode_v2(std::string_view line);
  Decoded reject_v2(std::optional<rpc::Id> id, std::string reason);
  std::optional<PendingRpc> take_response(const std::optional<rpc::Id>& id);
  std::expected<void, std::string> negotiate_v2(std::string_view payload);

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
  std::int64_t next_id_ = 0;
  ConnectionGeneration generation_ = 0;
  EventTrace* trace_ = nullptr;
  std::map<rpc::Id, PendingRpc> pending_;
  std::optional<StdioTransport> transport_;
};

}  // namespace mitten::acp_v1
