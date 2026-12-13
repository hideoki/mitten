#pragma once

#include <condition_variable>
#include <deque>
#include <future>
#include <mutex>
#include <set>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>

#include "acp_session.hpp"
#include "agent_connection.hpp"
#include "event_trace.hpp"
#include "json_rpc.hpp"
#include "session_manager.hpp"
#include "session_publication_store.hpp"
#include "stdio_transport.hpp"
#include "unique_queue.hpp"

namespace mitten {

class SessionManager::Impl {
public:
  Impl(AgentCommand command, std::string cwd, std::string resume_id, std::string protocol_log_path, bool prefer_v2,
       AgentDeadlines deadlines, std::optional<std::vector<std::string>> startup_roots);
  ~Impl();

  void start(bool terminal_auth, bool catalog_only = false);
  void shutdown();
  void subscribe(std::function<void()> wake);
  Publication read(SessionHandle handle);
  std::map<SessionHandle, Publication> read_all();
  std::shared_ptr<const SessionSnapshot> snapshot(SessionHandle handle) const;
  bool request_debug_snapshot(SessionHandle active, std::uint64_t request);
  std::optional<DebugSnapshot> take_debug_snapshot();
  EventTrace& event_trace() { return event_trace_; }
  std::expected<SessionHandle, std::string> open(SessionTarget invoking, std::string cwd,
                                                 std::optional<acp::SessionInfo> saved, SessionOpenOptions options);
  std::expected<void, std::string> complete_root_review(SessionTarget target,
                                                        std::optional<std::vector<std::string>> roots);
  std::expected<bool, std::string> submit_prompt(SessionTarget target, std::string prompt,
                                                 std::span<const acp::Content> attachments,
                                                 std::optional<IdleSubmission> idle);
  std::expected<bool, std::string> retry_prompt(SessionTarget target, std::uint64_t number);
  std::expected<void, std::string> cancel_turn(SessionTarget target);
  std::expected<bool, std::string> cancel_activity(SessionTarget target, const acp::ActivityId& activity);
  std::expected<void, std::string> cancel_creation(SessionTarget target);
  std::expected<bool, std::string> confirm_options(SessionTarget target);
  std::expected<bool, std::string> set_config(SessionTarget target, std::string_view id,
                                              const acp::ConfigValue& value);
  std::expected<rpc::Id, std::string> list_sessions(SessionTarget target, bool all,
                                                    const std::optional<std::string>& cursor,
                                                    std::string_view directory);
  std::expected<void, std::string> authenticate(SessionTarget target, std::string_view method);
  std::expected<void, std::string> refresh_quota(SessionTarget target);

  std::expected<SessionHandle, std::string> restart(SessionTarget target, AgentCommand command, RestartMode mode,
                                                    bool terminal_auth, bool force);
  std::expected<void, std::string> close(SessionTarget target);
  std::expected<SessionTarget, std::string> open_catalog(SessionTarget invoking, std::string cwd);
  void close_catalog(SessionTarget target, std::optional<rpc::Id> query, bool retain = false);
  std::expected<AgentCommand, std::string> connection_command(SessionTarget target);
  std::expected<bool, std::string> delete_history(SessionTarget target, std::string id);
  std::expected<bool, std::string> set_title(SessionTarget target, acp::TitleTarget title_target, std::string title);
  std::vector<SessionTitleChange> take_title_changes();
  std::expected<void, std::string> reopen(SessionTarget target, bool terminal_auth, SessionOpenOptions options);
  std::expected<void, std::string> begin_terminal_auth(SessionTarget target);
  std::expected<void, std::string> finish_terminal_auth(SessionTarget target, bool success);
  std::expected<void, std::string> logout(SessionTarget target);
  std::expected<void, std::string> choose_permission(SessionTarget target, std::uint64_t sequence,
                                                     std::optional<std::size_t> option);
  std::expected<void, std::string> answer_elicitation(SessionTarget target, std::uint64_t sequence,
                                                      acp::FormAction action,
                                                      std::optional<acp::FormValues> values);

private:
  static SessionHandle next_handle();
  static ConnectionGeneration next_generation();

  static acp::SessionInfo saved_info(const acp::Session& session);

  enum class TransitionKind { TerminalAuth, Logout };
  enum class TransitionAccess { None, Owner, RestartStopped, ForceRestart };
  using Clock = acp::AgentConnection::Clock;
  struct Transition {
    SessionHandle owner;
    TransitionKind kind;
  };

  struct Open {
    SessionHandle handle;
    std::optional<acp::SessionInfo> saved;
    bool retaining_buffer = false;
    SystemPromptSelection system_prompt{};
  };

  struct Connection {
    Connection(ConnectionGeneration generation, AgentCommand command, bool prefer_v2, bool catalog_only,
               AgentDeadlines deadlines);

    ConnectionGeneration generation;
    AgentCommand command;
    AgentIdentity identity;
    acp::AgentConnection protocol;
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
    acp::Session session;
    std::uint64_t transcript_epoch = 0;
    AgentIdentity identity;
    bool close_requested = false;
    bool abandoned_creation = false;
    std::optional<Clock::time_point> cancel_deadline;
    bool cancel_timed_out = false;
    std::optional<std::string> reopening_detached_id;
    std::optional<bool> reset_after_open;
    std::string remote_id;
    std::vector<rpc::Id> inbound_requests;
    // A dismissed catalog stays until its pending title requests settle.
    bool close_after_titles = false;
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

  // session_manager.cpp: post-command bookkeeping shared by every command.
  void command_applied(SessionHandle handle);

  // session_manager_executor.cpp: executor loop, transport wakes and drains, deadlines, and transport retirement.
  bool post(std::function<void()> operation);
  void run();
  void start_transport(Connection& connection);
  void wake_transport(ConnectionGeneration generation);
  void stop_transport(Connection& connection);
  void retire_connection(Connection& connection);
  void reap(const AgentIdentity& agent, std::unique_ptr<StdioTransport> transport);
  void run_reaper();
  void stop_reaper();
  void await_retired(const AgentIdentity& agent);
  void drain(ConnectionGeneration generation, std::size_t limit = 64);
  Clock::time_point next_deadline() const;
  Clock::time_point next_cancellation(const Connection& connection) const;
  void expire_deadlines();
  bool disconnect_after_reply_failure(Connection& connection);
  void apply_batch(Connection& connection, StdioTransport::Batch& batch);

  // session_manager_routing.cpp: frame routing, route tables, and title propagation.
  // Returns true when a fatal protocol error disconnected the connection.
  bool route(Connection& connection, std::string_view line);
  void route_response(Connection& connection, const acp::AgentConnection::PendingRpc& request,
                      const rpc::Incoming& message);
  void route_update(Connection& connection, const rpc::Incoming& message);
  void route_request(Connection& connection, const rpc::Incoming& message);
  void route_notification(Connection& connection, const rpc::Incoming& message);
  void update_routes(Buffer& buffer);
  void share_title_changes(Buffer& buffer);
  void report_connection(Connection& connection, std::string text);
  void connection_changed(const Connection& connection);
  Buffer* find_remote(const Connection& connection, std::string_view id);

  // session_manager_publication.cpp: snapshots and diagnostics.
  void publish(Buffer& buffer);
  void publish_changed();
  DebugSnapshot collect_debug_snapshot(SessionHandle active, std::uint64_t request, Clock::time_point requested);

  // session_manager_lifecycle.cpp: connection selection, opens, disconnection, and buffer removal.
  std::shared_ptr<Connection> make_connection(const AgentCommand& command, bool catalog_only = false);
  std::shared_ptr<Connection> find_shared_connection(const AgentIdentity& agent) const;
  void start_open(Buffer& buffer, bool terminal_auth);
  void start_next_open(Connection& connection);
  SessionHandle open_on_new_connection(const AgentCommand& command, std::string cwd,
                                       const std::optional<acp::SessionInfo>& saved = {},
                                       SessionOpenOptions options = {});
  std::expected<SessionHandle, std::string> reserve_open(const AgentCommand& command, std::string cwd,
                                                         std::optional<acp::SessionInfo> saved,
                                                         SessionOpenOptions options);
  std::optional<SessionHandle> find_saved_buffer(const AgentIdentity& agent, const acp::SessionInfo& saved,
                                                 const Connection* shared, SessionHandle except = 0) const;
  void disconnect(Connection& connection, std::string reason,
                  DebugSnapshot::Failure failure = DebugSnapshot::Failure::None);
  void remove_buffer(SessionHandle handle, bool retain_connection = false);
  std::optional<std::string> busy_buffer(const Buffer& invoking) const;
  void bind_buffer(Buffer& buffer, std::shared_ptr<Connection> connection);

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

  SessionPublicationStore publication_store_;

  std::mutex queue_mutex_;
  std::condition_variable work_;
  std::deque<std::function<void()>> queue_;
  // A connection with undrained input is queued once until the executor takes it.
  UniqueQueue<ConnectionGeneration> transport_pending_;
  bool stopping_ = false;
  struct Retiring {
    AgentIdentity agent;
    std::unique_ptr<StdioTransport> transport;
  };

  // Retired transports end their children here. The executor joins this thread before it exits.
  std::mutex reap_mutex_;
  std::condition_variable reap_work_;
  std::condition_variable reap_done_;
  std::deque<Retiring> reaping_;
  std::optional<AgentIdentity> reaping_now_;
  bool reap_stopping_ = false;
  std::thread reaper_;
  std::thread executor_;
};

}  // namespace mitten
