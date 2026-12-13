// Construction, per-buffer commands and the public API that delegates to the private implementation. Executor and
// transport handling, routing, lifecycle operations and publication live in the other session_manager_*.cpp units.
#include <atomic>
#include <utility>

#include "session_manager_impl.hpp"

namespace mitten {

ConnectionGeneration SessionManager::Impl::next_generation() {
  static std::atomic<ConnectionGeneration> sequence{0};
  return ++sequence;
}

SessionHandle SessionManager::Impl::next_handle() {
  static std::atomic<SessionHandle> sequence{0};
  return ++sequence;
}

namespace {

using State = acp::Session::State;
using Trace = EventTrace::Kind;

}  // namespace

SessionManager::Impl::Connection::Connection(ConnectionGeneration generation, AgentCommand command, bool prefer_v2,
                                             bool catalog_only, AgentDeadlines deadlines)
    : generation(generation),
      command(std::move(command)),
      identity(this->command.identity()),
      protocol(prefer_v2, deadlines),
      catalog_only(catalog_only) {}

SessionManager::Impl::Buffer::Buffer(SessionHandle handle, std::shared_ptr<Connection> connection, std::string cwd,
                                     std::string resume_id)
    : target{handle, connection->generation},
      connection(std::move(connection)),
      session(this->connection->protocol, std::move(cwd), std::move(resume_id), this->connection->command.session, {},
              handle),
      identity(this->connection->identity) {
  session.configure_system_prompt(this->connection->command);
}

SessionManager::Impl::Impl(AgentCommand command, std::string cwd, std::string resume_id, std::string protocol_log_path,
                           bool prefer_v2, AgentDeadlines deadlines,
                           std::optional<std::vector<std::string>> startup_roots)
    : command_(std::move(command)),
      startup_cwd_(std::move(cwd)),
      protocol_log_path_(std::move(protocol_log_path)),
      prefer_v2_(prefer_v2),
      deadlines_(deadlines),
      primary_handle_(next_handle()) {
  auto connection = make_connection(command_);
  const auto entry =
      buffers_.try_emplace(primary_handle_, primary_handle_, connection, startup_cwd_, std::move(resume_id)).first;
  if (startup_roots) entry->second.session.configure_workspace_roots(std::move(*startup_roots));
  publish(entry->second);
  reaper_ = std::thread([this] { run_reaper(); });
  try {
    executor_ = std::thread([this] { run(); });
  } catch (...) {
    stop_reaper();
    throw;
  }
}

SessionManager::Impl::~Impl() { shutdown(); }

void SessionManager::Impl::start(bool terminal_auth, bool catalog_only) {
  post([this, terminal_auth, catalog_only] {
    auto& buffer = buffers_.at(primary_handle_);
    if (buffer.connection->active) return;
    terminal_auth_ = terminal_auth;
    if (catalog_only) {
      buffer.connection->catalog_only = true;
      buffer.connection->opening = primary_handle_;
      start_transport(*buffer.connection);
      buffer.session.start_catalog(terminal_auth);
    } else {
      start_open(buffer, terminal_auth);
    }
    publish(buffer);
  });
}

void SessionManager::Impl::command_applied(SessionHandle handle) {
  const auto found = buffers_.find(handle);
  if (found == buffers_.end()) return;
  auto& buffer = found->second;
  auto& connection = *buffer.connection;
  if (disconnect_after_reply_failure(connection)) {
    retire_connection(connection);
    publish_changed();
    return;
  }
  if (!connection.opening && buffer.session.opening()) connection.opening = handle;
  update_routes(buffer);
  publish(buffer);
}

std::expected<bool, std::string> SessionManager::Impl::submit_prompt(SessionTarget target, std::string prompt,
                                                                     std::span<const acp::Content> attachments,
                                                                     std::optional<IdleSubmission> idle) {
  return execute(target,
                 [prompt = std::move(prompt), attachments,
                  idle = std::move(idle)](Buffer& buffer) mutable -> std::expected<bool, std::string> {
                   if (idle) {
                     const auto& session = buffer.session;
                     const auto state = session.state();
                     // ACP v2 accepts prompts during a turn, so idleness is checked here rather than by submit().
                     if (session.session_id() != idle->session_id)
                       return std::unexpected("this buffer now shows a different conversation");
                     if (buffer.connection->agent_stopped || state == State::Failed)
                       return std::unexpected("the agent is disconnected");
                     if (session.permission_sequence() || session.elicitation())
                       return std::unexpected("the session is waiting for your response");
                     if (state == State::Running || state == State::Cancelling)
                       return std::unexpected("the agent is busy");
                     if (state != State::Ready || !session.can_submit())
                       return std::unexpected("the session cannot accept a prompt");
                   }
                   return buffer.session.submit(std::move(prompt), attachments);
                 });
}

std::expected<bool, std::string> SessionManager::Impl::retry_prompt(SessionTarget target, std::uint64_t number) {
  return execute(target, [number](Buffer& buffer) -> std::expected<bool, std::string> {
    return buffer.session.retry_prompt(number);
  });
}

std::expected<void, std::string> SessionManager::Impl::cancel_turn(SessionTarget target) {
  return execute(target, [this](Buffer& buffer) -> std::expected<void, std::string> {
    if (buffer.session.can_cancel())
      event_trace_.record(Trace::TurnCancelRequested, buffer.target.handle, buffer.target.generation);
    return buffer.session.cancel();
  });
}

std::expected<bool, std::string> SessionManager::Impl::cancel_activity(SessionTarget target,
                                                                       const acp::ActivityId& activity) {
  return execute(target, [&activity](Buffer& buffer) -> std::expected<bool, std::string> {
    return buffer.session.cancel_activity(activity);
  });
}

std::expected<bool, std::string> SessionManager::Impl::confirm_options(SessionTarget target) {
  return execute(target, [](Buffer& buffer) -> std::expected<bool, std::string> {
    auto& connection = *buffer.connection;
    const bool defer = buffer.session.state() == State::ReviewingOptions && connection.opening.has_value();
    if (!buffer.session.confirm_options(defer)) return false;
    if (defer) connection.pending_opens.push_back({buffer.target.handle, {}});
    return true;
  });
}

std::expected<bool, std::string> SessionManager::Impl::set_config(SessionTarget target, std::string_view id,
                                                                  const acp::ConfigValue& value) {
  return execute(target, [id, &value](Buffer& buffer) -> std::expected<bool, std::string> {
    return buffer.session.set_config(id, value);
  });
}

std::expected<rpc::Id, std::string> SessionManager::Impl::list_sessions(SessionTarget target, bool all,
                                                                        const std::optional<std::string>& cursor,
                                                                        std::string_view directory) {
  return execute(target, [all, &cursor, directory](Buffer& buffer) {
    return buffer.session.list_sessions(all, cursor, directory);
  });
}

std::expected<void, std::string> SessionManager::Impl::authenticate(SessionTarget target, std::string_view method) {
  return execute(target, [method](Buffer& buffer) -> std::expected<void, std::string> {
    buffer.session.authenticate(method);
    return {};
  });
}

SessionManager::SessionManager(AgentCommand command, std::string cwd, std::string resume_id,
                               std::string protocol_log_path, bool prefer_v2, AgentDeadlines deadlines,
                               std::optional<std::vector<std::string>> startup_roots)
    : impl_(std::make_unique<Impl>(std::move(command), std::move(cwd), std::move(resume_id),
                                   std::move(protocol_log_path), prefer_v2, deadlines, std::move(startup_roots))) {}

SessionManager::~SessionManager() = default;

void SessionManager::start(bool terminal_auth, bool catalog_only) { impl_->start(terminal_auth, catalog_only); }

void SessionManager::shutdown() { impl_->shutdown(); }

void SessionManager::subscribe(std::function<void()> wake) { impl_->subscribe(std::move(wake)); }

SessionPublication SessionManager::read(SessionHandle handle) { return impl_->read(handle); }

std::map<SessionHandle, SessionPublication> SessionManager::read_all() { return impl_->read_all(); }

std::shared_ptr<const SessionSnapshot> SessionManager::snapshot(SessionHandle handle) const {
  return impl_->snapshot(handle);
}

bool SessionManager::request_debug_snapshot(SessionHandle active, std::uint64_t request) {
  return impl_->request_debug_snapshot(active, request);
}

std::optional<SessionDebugSnapshot> SessionManager::take_debug_snapshot() { return impl_->take_debug_snapshot(); }

EventTrace& SessionManager::event_trace() { return impl_->event_trace(); }

std::expected<SessionHandle, std::string> SessionManager::open(SessionTarget invoking, std::string cwd,
                                                               std::optional<acp::SessionInfo> saved,
                                                               SessionOpenOptions options) {
  return impl_->open(invoking, std::move(cwd), std::move(saved), std::move(options));
}

std::expected<void, std::string> SessionManager::complete_root_review(SessionTarget target,
                                                                      std::optional<std::vector<std::string>> roots) {
  return impl_->complete_root_review(target, std::move(roots));
}

std::expected<bool, std::string> SessionManager::submit_prompt(SessionTarget target, std::string prompt,
                                                               std::span<const acp::Content> attachments,
                                                               std::optional<IdleSubmission> idle) {
  return impl_->submit_prompt(target, std::move(prompt), attachments, std::move(idle));
}

std::expected<bool, std::string> SessionManager::retry_prompt(SessionTarget target, std::uint64_t number) {
  return impl_->retry_prompt(target, number);
}

std::expected<void, std::string> SessionManager::cancel_turn(SessionTarget target) {
  return impl_->cancel_turn(target);
}

std::expected<bool, std::string> SessionManager::cancel_activity(SessionTarget target,
                                                                 const acp::ActivityId& activity) {
  return impl_->cancel_activity(target, activity);
}

std::expected<bool, std::string> SessionManager::confirm_options(SessionTarget target) {
  return impl_->confirm_options(target);
}

std::expected<bool, std::string> SessionManager::set_config(SessionTarget target, std::string_view id,
                                                            const acp::ConfigValue& value) {
  return impl_->set_config(target, id, value);
}

std::expected<rpc::Id, std::string> SessionManager::list_sessions(SessionTarget target, bool all,
                                                                  const std::optional<std::string>& cursor,
                                                                  std::string_view directory) {
  return impl_->list_sessions(target, all, cursor, directory);
}

std::expected<void, std::string> SessionManager::authenticate(SessionTarget target, std::string_view method) {
  return impl_->authenticate(target, method);
}

std::expected<void, std::string> SessionManager::refresh_quota(SessionTarget target) {
  return impl_->refresh_quota(target);
}

std::expected<void, std::string> SessionManager::cancel_creation(SessionTarget target) {
  return impl_->cancel_creation(target);
}

std::expected<SessionHandle, std::string> SessionManager::restart(SessionTarget target, AgentCommand command,
                                                                  RestartMode mode, bool terminal_auth, bool force) {
  return impl_->restart(target, std::move(command), mode, terminal_auth, force);
}

std::expected<void, std::string> SessionManager::close(SessionTarget target) { return impl_->close(target); }

std::expected<SessionTarget, std::string> SessionManager::open_catalog(SessionTarget invoking, std::string cwd) {
  return impl_->open_catalog(invoking, std::move(cwd));
}

void SessionManager::close_catalog(SessionTarget target, std::optional<rpc::Id> query, bool retain) {
  impl_->close_catalog(target, std::move(query), retain);
}

std::expected<AgentCommand, std::string> SessionManager::connection_command(SessionTarget target) {
  return impl_->connection_command(target);
}

std::expected<bool, std::string> SessionManager::delete_history(SessionTarget target, std::string id) {
  return impl_->delete_history(target, std::move(id));
}

std::expected<bool, std::string> SessionManager::set_title(SessionTarget target, acp::TitleTarget title_target,
                                                           std::string title) {
  return impl_->set_title(target, std::move(title_target), std::move(title));
}

std::vector<SessionTitleChange> SessionManager::take_title_changes() { return impl_->take_title_changes(); }

std::expected<void, std::string> SessionManager::reopen(SessionTarget target, bool terminal_auth,
                                                        SessionOpenOptions options) {
  return impl_->reopen(target, terminal_auth, std::move(options));
}

std::expected<void, std::string> SessionManager::begin_terminal_auth(SessionTarget target) {
  return impl_->begin_terminal_auth(target);
}

std::expected<void, std::string> SessionManager::finish_terminal_auth(SessionTarget target, bool success) {
  return impl_->finish_terminal_auth(target, success);
}

std::expected<void, std::string> SessionManager::logout(SessionTarget target) { return impl_->logout(target); }

std::expected<void, std::string> SessionManager::choose_permission(SessionTarget target, std::uint64_t sequence,
                                                                   std::optional<std::size_t> option) {
  return impl_->choose_permission(target, sequence, option);
}

std::expected<void, std::string> SessionManager::answer_elicitation(SessionTarget target, std::uint64_t sequence,
                                                                    acp::FormAction action,
                                                                    std::optional<acp::FormValues> values) {
  return impl_->answer_elicitation(target, sequence, action, std::move(values));
}

}  // namespace mitten
