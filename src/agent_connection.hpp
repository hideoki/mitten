#pragma once

#include <map>

#include "acp_types.hpp"
#include "stdio_transport.hpp"

namespace mitten::acp_v1 {

class AgentConnection {
public:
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

  explicit AgentConnection(bool prefer_v2 = false);
  AgentConnection(Send send, bool prefer_v2 = false);
  void replace_transport(const AgentCommand& command, std::function<void()> notify, const std::string& log_path);
  StdioTransport::Batch drain(std::size_t limit);
  StdioTransport::Batch stop_transport();

  template <class T>
  bool send(const T& message) {
    auto encoded = glz::write_json(message);
    if (!encoded) return false;
    if (transport_) return transport_->send(std::move(*encoded));
    return send_ && send_(std::move(*encoded));
  }

  template <class Params>
  std::optional<rpc::Id> request(std::string_view method, const Params& params) {
    const rpc::Id id = ++next_id_;
    if (!send(rpc::Request<Params>{.id = id, .method = method, .params = params})) return {};
    pending_.emplace(id, method);
    return id;
  }

  struct Decoded {
    std::optional<rpc::Incoming> message{};
    std::string diagnostic{};
    bool fatal = false;
  };
  Decoded decode(std::string_view line);

  bool take_response(const std::optional<rpc::Id>& id) { return id && pending_.erase(*id) != 0; }
  bool has_pending(const rpc::Id& id) const { return pending_.contains(id); }
  void clear_pending() { pending_.clear(); }
  std::optional<rpc::Id> initialize(bool terminal_auth);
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
  Decoded decode_v2(std::string_view line);
  Decoded reject_v2(std::optional<rpc::Id> id, std::string reason);
  std::optional<rpc::Id> initialize_v2();
  std::expected<void, std::string> negotiate_v2(std::string_view payload);

  Send send_;
  bool use_v2_ = false;
  bool fallback_ = false;
  bool terminal_auth_ = false;
  std::string agent_;
  std::string agent_name_;
  Capabilities capabilities_;
  std::vector<AuthMethod> auth_methods_;
  std::int64_t next_id_ = 0;
  std::map<rpc::Id, std::string> pending_;
  std::optional<StdioTransport> transport_;
};

}  // namespace mitten::acp_v1
