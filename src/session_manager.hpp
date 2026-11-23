#pragma once

#include <condition_variable>
#include <future>
#include <memory>

#include "acp_v1.hpp"

namespace mitten {

struct SessionTarget {
  SessionHandle handle = 0;
  ConnectionGeneration generation = 0;

  auto operator<=>(const SessionTarget&) const = default;
};

class SessionSnapshot {
public:
  explicit SessionSnapshot(std::string cwd);
  SessionSnapshot(SessionTarget target, std::uint64_t revision, const acp_v1::Session& session);

  SessionTarget target() const { return target_; }
  std::uint64_t revision() const { return revision_; }
  acp_v1::Session::State state() const { return state_; }
  std::string_view status() const { return status_; }
  std::string_view cwd() const { return cwd_; }
  std::string_view agent() const { return agent_; }
  std::string_view session_id() const { return session_id_; }
  int protocol_version() const { return protocol_version_; }
  bool catalog_pending() const { return catalog_pending_; }
  bool can_submit() const { return can_submit_; }
  bool can_cancel() const { return can_cancel_; }
  bool can_delete_sessions() const { return can_delete_sessions_; }
  bool can_reopen_sessions() const { return can_reopen_sessions_; }
  bool can_authenticate() const { return can_authenticate_; }
  bool supports_images() const { return supports_images_; }
  std::size_t pending_prompt_count() const { return pending_prompt_count_; }
  const auto& background() const { return background_; }
  bool can_cancel_activity(const acp_v1::ActivityId& id) const { return cancellable_activities_.contains(id); }
  const auto& commands() const { return commands_; }
  const auto& auth_methods() const { return auth_methods_; }
  const auto& config_options() const { return config_options_; }
  const auto& plans() const { return plans_; }
  const auto& context_usage() const { return context_usage_; }
  const auto& session_cost() const { return session_cost_; }
  const auto& session_metadata() const { return session_metadata_; }
  const auto& unanswered_prompts() const { return unanswered_prompts_; }
  const acp_v1::PermissionRequest* permission() const { return permission_ ? &*permission_ : nullptr; }
  const acp_v1::ElicitationForm* form() const { return form_ ? &*form_ : nullptr; }
  const acp_v1::UrlElicitation* url_elicitation() const { return url_elicitation_ ? &*url_elicitation_ : nullptr; }
  std::optional<std::uint64_t> permission_sequence() const { return permission_sequence_; }
  std::optional<std::uint64_t> elicitation_sequence() const { return elicitation_sequence_; }

  struct UnansweredSummary {
    std::uint64_t number;
    std::string session_id;
    std::string text;
  };

private:
  SessionTarget target_;
  std::uint64_t revision_ = 0;
  acp_v1::Session::State state_ = acp_v1::Session::State::Closed;
  std::string status_;
  std::string cwd_;
  std::string agent_;
  std::string session_id_;
  int protocol_version_ = 1;
  bool catalog_pending_ = false;
  bool can_submit_ = false;
  bool can_cancel_ = false;
  bool can_delete_sessions_ = false;
  bool can_reopen_sessions_ = false;
  bool can_authenticate_ = false;
  bool supports_images_ = false;
  std::size_t pending_prompt_count_ = 0;
  std::optional<std::vector<acp_v1::ActivityId>> background_;
  std::set<acp_v1::ActivityId> cancellable_activities_;
  std::vector<acp_v1::Command> commands_;
  std::vector<acp_v1::AuthMethod> auth_methods_;
  std::vector<acp_v1::ConfigOption> config_options_;
  std::vector<acp_v1::Plan> plans_;
  std::optional<acp_v1::ContextUsage> context_usage_;
  std::optional<acp_v1::SessionCost> session_cost_;
  acp_v1::SessionMetadata session_metadata_;
  std::vector<UnansweredSummary> unanswered_prompts_;
  std::optional<acp_v1::PermissionRequest> permission_;
  std::optional<acp_v1::ElicitationForm> form_;
  std::optional<acp_v1::UrlElicitation> url_elicitation_;
  std::optional<std::uint64_t> permission_sequence_;
  std::optional<std::uint64_t> elicitation_sequence_;
};

class SessionManager {
public:
  struct Publication {
    std::shared_ptr<const SessionSnapshot> snapshot;
    std::vector<acp_v1::Event> events;
    bool reset_transcript = false;
    std::optional<acp_v1::SessionPage> session_page{};
    std::optional<std::vector<acp_v1::SessionInfo>> recent_sessions{};
    std::optional<std::string> deleted_session{};
  };

  SessionManager(AgentCommand command, std::string cwd, std::string resume_id, std::string protocol_log_path,
                 bool prefer_v2);
  ~SessionManager();

  void start(bool terminal_auth);
  void shutdown();
  void subscribe(std::function<void()> wake);
  Publication read(SessionHandle handle = 0);
  std::map<SessionHandle, Publication> read_all();
  std::shared_ptr<const SessionSnapshot> snapshot(SessionHandle handle = 0) const;
  std::expected<SessionHandle, std::string> open(SessionTarget invoking, std::string cwd,
                                                 std::optional<acp_v1::SessionInfo> saved = {});

  template <class F>
  auto command(SessionTarget target, F operation)
      -> std::expected<std::invoke_result_t<F, acp_v1::Session&>, std::string> {
    return execute(target,
                   [operation = std::move(operation)](Buffer& buffer) mutable { return operation(buffer.session); });
  }

  std::expected<SessionHandle, std::string> restart(SessionTarget target, AgentCommand command, std::string resume_id,
                                                    bool terminal_auth);
  std::expected<void, std::string> close(SessionTarget target);
  std::expected<bool, std::string> delete_history(SessionTarget target, std::string id);
  std::expected<void, std::string> reopen(SessionTarget target, bool terminal_auth = false);
  std::expected<void, std::string> begin_terminal_auth(SessionTarget target);
  std::expected<std::optional<std::string>, std::string> finish_terminal_auth(SessionTarget target, bool success);
  std::expected<void, std::string> logout(SessionTarget target);
  std::expected<void, std::string> choose_permission(SessionTarget target, std::uint64_t sequence, std::size_t option);
  std::expected<void, std::string> answer_elicitation(SessionTarget target, std::uint64_t sequence,
                                                      acp_v1::FormAction action,
                                                      std::optional<acp_v1::FormValues> values);

private:
  static SessionHandle next_handle();
  static ConnectionGeneration next_generation();
  using AgentIdentity = std::variant<std::string, std::vector<std::string>>;
  static AgentIdentity identity(const AgentCommand& command);
  static acp_v1::SessionInfo saved_info(const acp_v1::Session& session);

  enum class TransitionKind { TerminalAuth, Logout };
  struct Transition {
    SessionHandle owner;
    TransitionKind kind;
  };

  struct Buffer {
    Buffer(SessionTarget target, acp_v1::AgentConnection& connection, std::string cwd, std::string resume_id,
           const AgentCommand& command);

    SessionTarget target;
    acp_v1::Session session;
    std::uint64_t transcript_epoch = 0;
    AgentIdentity identity;
    bool close_requested = false;
    std::optional<std::string> reopening_detached_id;
    std::optional<bool> reset_after_open;
    std::string remote_id;
    std::vector<rpc::Id> inbound_requests;
  };

  struct Open {
    SessionHandle handle;
    std::optional<acp_v1::SessionInfo> saved;
    bool retaining_buffer = false;
  };

  template <class F>
  auto execute(SessionTarget target, F operation, bool transition_command = false)
      -> std::expected<std::invoke_result_t<F, Buffer&>, std::string> {
    using Result = std::invoke_result_t<F, Buffer&>;
    using Reply = std::expected<Result, std::string>;
    auto reply = dispatch([this, target, operation = std::move(operation), transition_command]() mutable -> Reply {
      auto entry = buffers_.find(target.handle);
      if (entry == buffers_.end() || target != entry->second.target) {
        return std::unexpected("The session connection changed.");
      }
      if (transition_ && (!transition_command || transition_->owner != target.handle)) {
        return std::unexpected("The agent connection is changing.");
      }
      auto& buffer = entry->second;
      if constexpr (std::is_void_v<Result>) {
        operation(buffer);
        command_applied(target.handle);
        return {};
      } else {
        auto result = operation(buffer);
        command_applied(target.handle);
        return result;
      }
    });
    if (!reply) return std::unexpected(std::move(reply.error()));
    return std::move(*reply);
  }

  template <class F>
  auto dispatch(F operation) -> std::expected<std::invoke_result_t<F>, std::string> {
    using Reply = std::expected<std::invoke_result_t<F>, std::string>;
    auto task = std::make_shared<std::packaged_task<Reply()>>(
        [operation = std::move(operation)]() mutable -> Reply { return operation(); });
    auto future = task->get_future();
    if (!post([task = std::move(task)] { (*task)(); })) {
      return std::unexpected("The session manager is shutting down.");
    }
    return future.get();
  }

  bool post(std::function<void()> operation);
  void run();
  void start_transport();
  void wake_transport();
  void publish(Buffer& buffer);
  void notify_subscriber();
  void stop_transport();
  bool drain();
  void apply_batch(StdioTransport::Batch& batch);
  void route(std::string_view line);
  void route_response(const acp_v1::AgentConnection::PendingRpc& request, const rpc::Incoming& message);
  void route_update(const rpc::Incoming& message);
  void route_request(const rpc::Incoming& message);
  void route_notification(const rpc::Incoming& message);
  void update_routes(Buffer& buffer);
  void command_applied(SessionHandle handle);
  void publish_changed();
  void start_next_open();
  std::expected<SessionHandle, std::string> reserve_open(std::string cwd, std::optional<acp_v1::SessionInfo> saved);
  void disconnect(std::string reason);
  void remove_buffer(SessionHandle handle);
  std::optional<std::string> busy_buffer(SessionHandle invoking) const;
  void report_connection(std::string text);
  void reset_connection(Buffer& buffer);
  Buffer* find_remote(std::string_view id);
  Buffer& primary() { return buffers_.at(primary_handle_); }

  AgentCommand command_;
  const std::string protocol_log_path_;
  const bool prefer_v2_;
  const SessionHandle primary_handle_;
  ConnectionGeneration generation_;
  acp_v1::AgentConnection connection_;
  std::map<SessionHandle, Buffer> buffers_;
  std::map<std::string, SessionHandle, std::less<>> remote_routes_;
  std::map<rpc::Id, SessionHandle> inbound_routes_;
  std::set<std::string, std::less<>> detached_ids_;
  std::optional<Transition> transition_;
  std::set<SessionHandle> changed_;
  std::deque<Open> pending_opens_;
  std::optional<SessionHandle> opening_;
  bool connected_ = false;
  bool terminal_auth_ = false;
  std::uint64_t revision_ = 0;

  mutable std::mutex publication_mutex_;
  std::map<SessionHandle, Publication> publications_;
  std::function<void()> subscriber_;
  bool repaint_pending_ = false;

  std::mutex queue_mutex_;
  std::condition_variable work_;
  std::deque<std::function<void()>> queue_;
  bool transport_pending_ = false;
  bool stopping_ = false;
  std::thread executor_;
};

}  // namespace mitten
