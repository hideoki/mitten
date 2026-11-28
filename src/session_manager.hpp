#pragma once

#include <atomic>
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

struct SessionOpenOptions {
  std::optional<std::vector<std::string>> roots{};
  SystemPromptSelection system_prompt{};
};

class SessionSnapshot {
public:
  explicit SessionSnapshot(std::string cwd);
  SessionSnapshot(SessionTarget target, std::uint64_t revision, const acp_v1::Session& session,
                  const AgentCommand& command, bool catalog_only, bool agent_stopped, bool cancel_timed_out);

  SessionTarget target() const { return target_; }
  std::uint64_t revision() const { return revision_; }
  acp_v1::Session::State state() const { return state_; }
  std::uint64_t completed_turns() const { return completed_turns_; }
  const auto& turn_timing() const { return turn_timing_; }
  bool awaiting_first_prompt() const { return awaiting_first_prompt_; }
  std::string_view status() const { return status_; }
  std::string_view cwd() const { return cwd_; }
  const auto& additional_directories() const { return additional_directories_; }
  bool needs_root_review() const { return needs_root_review_; }
  std::string_view agent() const { return agent_; }
  std::string_view agent_label() const { return agent_label_; }
  PromptSnippetContext snippet_context() const {
    return prompt_snippet_context(agent_name_, preset_name_, cwd_, config_options_);
  }
  std::string_view session_id() const { return session_id_; }
  bool has_saved_session() const { return has_saved_session_; }
  int protocol_version() const { return protocol_version_; }
  bool catalog_only() const { return catalog_only_; }
  bool agent_stopped() const { return agent_stopped_; }
  bool cancel_timed_out() const { return cancel_timed_out_; }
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
  const acp_v1::Elicitation* elicitation() const { return elicitation_ ? &*elicitation_ : nullptr; }
  const acp_v1::Elicitation* catalog_elicitation() const {
    return catalog_elicitation_ ? &*catalog_elicitation_ : nullptr;
  }
  const acp_v1::ElicitationForm* form() const { return elicitation_ ? elicitation_->form() : nullptr; }
  const acp_v1::UrlElicitation* url_elicitation() const { return elicitation_ ? elicitation_->url() : nullptr; }
  std::optional<std::uint64_t> permission_sequence() const { return permission_sequence_; }
  std::optional<std::uint64_t> elicitation_sequence() const {
    return elicitation_ ? std::optional{elicitation_->sequence} : std::nullopt;
  }
  bool changed_interaction_or_state(const SessionSnapshot* previous) const;

  struct UnansweredSummary {
    std::uint64_t number;
    std::string session_id;
    std::string text;
  };

private:
  SessionTarget target_;
  std::uint64_t revision_ = 0;
  acp_v1::Session::State state_ = acp_v1::Session::State::Closed;
  std::uint64_t completed_turns_ = 0;
  std::optional<acp_v1::Session::TurnTiming> turn_timing_;
  bool awaiting_first_prompt_ = false;
  std::string status_;
  std::string cwd_;
  std::vector<std::string> additional_directories_;
  bool needs_root_review_ = false;
  std::string agent_;
  std::string agent_label_;
  std::string agent_name_;
  std::string preset_name_;
  std::string session_id_;
  bool has_saved_session_ = false;
  int protocol_version_ = 1;
  bool catalog_only_ = false;
  bool agent_stopped_ = false;
  bool cancel_timed_out_ = false;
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
  std::optional<acp_v1::Elicitation> elicitation_;
  std::optional<acp_v1::Elicitation> catalog_elicitation_;
  std::optional<std::uint64_t> permission_sequence_;
};

class SessionManager {
public:
  struct DebugSnapshot {
    enum class Failure { None, Transport, Protocol, Timeout, Setup };
    struct BufferInfo {
      SessionTarget target;
      acp_v1::Session::State state;
      bool catalog;
    };
    struct ConnectionInfo {
      ConnectionGeneration generation;
      int protocol_version;
      bool active;
      bool agent_stopped;
      bool changing;
      bool cancel_timed_out;
      Failure failure;
      std::size_t queued_opens;
      std::size_t incoming_requests;
      acp_v1::AgentConnection::RequestStats requests;
      std::optional<StdioTransport::QueueStats> queues;
    };
    struct ManagerQueues {
      std::size_t operations;
      std::size_t transport_notifications;
    };
    std::uint64_t request;
    std::chrono::milliseconds collection_delay;
    std::size_t buffer_count;
    std::size_t connection_count;
    std::vector<BufferInfo> buffers{};
    std::optional<ConnectionInfo> active_connection{};
    std::optional<ManagerQueues> manager_queues{};
  };

  struct Publication {
    std::shared_ptr<const SessionSnapshot> snapshot;
    std::vector<acp_v1::Event> events;
    bool reset_transcript = false;
    std::optional<acp_v1::CatalogReply> catalog_reply{};
    std::optional<std::vector<acp_v1::SessionInfo>> recent_sessions{};
    std::optional<std::string> deleted_session{};
  };

  SessionManager(AgentCommand command, std::string cwd, std::string resume_id, std::string protocol_log_path,
                 bool prefer_v2, AgentDeadlines deadlines = {},
                 std::optional<std::vector<std::string>> startup_roots = {});
  ~SessionManager();

  void start(bool terminal_auth);
  void shutdown();
  void subscribe(std::function<void()> wake);
  Publication read(SessionHandle handle = 0);
  std::map<SessionHandle, Publication> read_all();
  std::shared_ptr<const SessionSnapshot> snapshot(SessionHandle handle = 0) const;
  bool request_debug_snapshot(SessionHandle active, std::uint64_t request);
  std::optional<DebugSnapshot> take_debug_snapshot();
  EventTrace& event_trace() { return event_trace_; }
  std::expected<SessionHandle, std::string> open(SessionTarget invoking, std::string cwd,
                                                 std::optional<acp_v1::SessionInfo> saved = {},
                                                 SessionOpenOptions options = {});
  std::expected<void, std::string> complete_root_review(SessionTarget target,
                                                        std::optional<std::vector<std::string>> roots);
  std::expected<bool, std::string> submit_prompt(SessionTarget target, std::string prompt,
                                                 std::span<const acp_v1::Content> attachments = {});
  std::expected<bool, std::string> retry_prompt(SessionTarget target, std::uint64_t number);
  std::expected<void, std::string> cancel_turn(SessionTarget target);
  std::expected<bool, std::string> cancel_activity(SessionTarget target, const acp_v1::ActivityId& activity);
  std::expected<bool, std::string> set_config(SessionTarget target, std::string_view id,
                                              const acp_v1::ConfigValue& value);
  std::expected<bool, std::string> list_recent_sessions(SessionTarget target);
  std::expected<rpc::Id, std::string> list_sessions(SessionTarget target, bool all,
                                                    const std::optional<std::string>& cursor = {},
                                                    std::string_view directory = {});
  std::expected<void, std::string> authenticate(SessionTarget target, std::string_view method);

  enum class RestartMode { Reopen, NewSession };

  std::expected<SessionHandle, std::string> restart(SessionTarget target, AgentCommand command, RestartMode mode,
                                                    bool terminal_auth, bool force = false);
  std::expected<void, std::string> close(SessionTarget target);
  std::expected<SessionTarget, std::string> open_catalog(SessionTarget invoking, std::string cwd);
  void close_catalog(SessionTarget target, std::optional<rpc::Id> query);
  std::expected<AgentCommand, std::string> connection_command(SessionTarget target);
  std::expected<bool, std::string> delete_history(SessionTarget target, std::string id);
  std::expected<void, std::string> reopen(SessionTarget target, bool terminal_auth = false,
                                          SessionOpenOptions options = {});
  std::expected<void, std::string> begin_terminal_auth(SessionTarget target);
  std::expected<void, std::string> finish_terminal_auth(SessionTarget target, bool success);
  std::expected<void, std::string> logout(SessionTarget target);
  std::expected<void, std::string> choose_permission(SessionTarget target, std::uint64_t sequence,
                                                     std::optional<std::size_t> option);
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
  enum class TransitionAccess { None, Owner, RestartStopped, ForceRestart };
  using Clock = acp_v1::AgentConnection::Clock;
  struct Transition {
    SessionHandle owner;
    TransitionKind kind;
  };

  struct Open {
    SessionHandle handle;
    std::optional<acp_v1::SessionInfo> saved;
    bool retaining_buffer = false;
    SystemPromptSelection system_prompt{};
  };

  struct Connection {
    Connection(ConnectionGeneration generation, AgentCommand command, bool prefer_v2, bool catalog_only,
               AgentDeadlines deadlines);

    ConnectionGeneration generation;
    AgentCommand command;
    AgentIdentity identity;
    acp_v1::AgentConnection protocol;
    bool catalog_only;
    bool active = false;
    bool agent_stopped = false;
    DebugSnapshot::Failure failure = DebugSnapshot::Failure::None;
    Clock::time_point stopped_at{};
    std::map<std::string, SessionHandle, std::less<>> remote_routes;
    std::map<rpc::Id, SessionHandle> inbound_routes;
    std::set<std::string, std::less<>> detached_ids;
    std::optional<Transition> transition;
    std::deque<Open> pending_opens;
    std::optional<SessionHandle> opening;
  };

  struct Buffer {
    Buffer(SessionHandle handle, std::shared_ptr<Connection> connection, std::string cwd, std::string resume_id);

    SessionTarget target;
    std::shared_ptr<Connection> connection;
    acp_v1::Session session;
    std::uint64_t transcript_epoch = 0;
    AgentIdentity identity;
    bool close_requested = false;
    std::optional<Clock::time_point> cancel_deadline;
    bool cancel_timed_out = false;
    std::optional<std::string> reopening_detached_id;
    std::optional<bool> reset_after_open;
    std::string remote_id;
    std::vector<rpc::Id> inbound_requests;
  };

  template <class F>
  auto execute(SessionTarget target, F operation, TransitionAccess access = TransitionAccess::None)
      -> std::invoke_result_t<F, Buffer&> {
    using Reply = std::invoke_result_t<F, Buffer&>;
    return dispatch([this, target, operation = std::move(operation), access]() mutable -> Reply {
      auto entry = buffers_.find(target.handle);
      if (entry == buffers_.end() || target != entry->second.target) {
        return std::unexpected("The session connection changed.");
      }
      const auto& connection = *entry->second.connection;
      const auto& transition = connection.transition;
      const bool restart_busy = access == TransitionAccess::ForceRestart ||
                                (access == TransitionAccess::RestartStopped && connection.agent_stopped);
      if (transition && !(access == TransitionAccess::Owner && transition->owner == target.handle) &&
          !(restart_busy && transition->kind == TransitionKind::Logout)) {
        return std::unexpected("The agent connection is changing.");
      }
      auto result = operation(entry->second);
      command_applied(target.handle);
      return result;
    });
  }

  template <class F>
  auto dispatch(F operation) -> std::invoke_result_t<F> {
    auto task = std::make_shared<std::packaged_task<std::invoke_result_t<F>()>>(std::move(operation));
    auto future = task->get_future();
    if (!post([task = std::move(task)] { (*task)(); })) {
      return std::unexpected("The session manager is shutting down.");
    }
    return future.get();
  }

  bool post(std::function<void()> operation);
  void run();
  std::shared_ptr<Connection> make_connection(const AgentCommand& command, bool catalog_only = false);
  std::shared_ptr<Connection> find_shared_connection(const AgentIdentity& agent) const;
  void start_transport(Connection& connection);
  void wake_transport(ConnectionGeneration generation);
  void publish(Buffer& buffer);
  DebugSnapshot collect_debug_snapshot(SessionHandle active, std::uint64_t request, Clock::time_point requested);
  void notify_subscriber();
  void stop_transport(Connection& connection);
  void retire_connection(Connection& connection);
  void drain(ConnectionGeneration generation, std::size_t limit = 64);
  Clock::time_point next_deadline() const;
  Clock::time_point next_cancellation(const Connection& connection) const;
  void expire_deadlines();
  void apply_batch(Connection& connection, StdioTransport::Batch& batch);
  void route(Connection& connection, std::string_view line);
  void route_response(Connection& connection, const acp_v1::AgentConnection::PendingRpc& request,
                      const rpc::Incoming& message);
  void route_update(Connection& connection, const rpc::Incoming& message);
  void route_request(Connection& connection, const rpc::Incoming& message);
  void route_notification(Connection& connection, const rpc::Incoming& message);
  void update_routes(Buffer& buffer);
  void command_applied(SessionHandle handle);
  void publish_changed();
  void start_open(Buffer& buffer, bool terminal_auth);
  void start_next_open(Connection& connection);
  SessionHandle open_on_new_connection(const AgentCommand& command, std::string cwd,
                                       const std::optional<acp_v1::SessionInfo>& saved = {},
                                       SessionOpenOptions options = {});
  std::expected<SessionHandle, std::string> reserve_open(const AgentCommand& command, std::string cwd,
                                                         std::optional<acp_v1::SessionInfo> saved,
                                                         SessionOpenOptions options);
  std::optional<SessionHandle> find_saved_buffer(const AgentIdentity& agent, const acp_v1::SessionInfo& saved,
                                                const Connection* shared, SessionHandle except = 0) const;
  void disconnect(Connection& connection, std::string reason,
                  DebugSnapshot::Failure failure = DebugSnapshot::Failure::None);
  void remove_buffer(SessionHandle handle);
  std::optional<std::string> busy_buffer(const Buffer& invoking) const;
  void report_connection(Connection& connection, std::string text);
  void bind_buffer(Buffer& buffer, std::shared_ptr<Connection> connection);
  Buffer* find_remote(const Connection& connection, std::string_view id);

  AgentCommand command_;
  const std::string startup_cwd_;
  const std::string protocol_log_path_;
  const bool prefer_v2_;
  const AgentDeadlines deadlines_;
  const SessionHandle primary_handle_;
  EventTrace event_trace_;
  std::map<ConnectionGeneration, std::shared_ptr<Connection>> connections_;
  std::map<SessionHandle, Buffer> buffers_;
  std::set<SessionHandle> changed_;
  bool terminal_auth_ = false;
  std::uint64_t revision_ = 0;

  mutable std::mutex publication_mutex_;
  std::map<SessionHandle, Publication> publications_;
  std::function<void()> subscriber_;
  bool repaint_pending_ = false;
  std::optional<DebugSnapshot> debug_snapshot_;
  std::atomic_bool debug_snapshot_pending_ = false;

  std::mutex queue_mutex_;
  std::condition_variable work_;
  std::deque<std::function<void()>> queue_;
  std::deque<ConnectionGeneration> transport_pending_;
  std::set<ConnectionGeneration> queued_transport_;
  bool stopping_ = false;
  std::thread executor_;
};

}  // namespace mitten
