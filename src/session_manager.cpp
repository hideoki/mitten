#include <signal.h>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <utility>

#include "acp_wire.hpp"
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

using acp::Session;
using State = Session::State;
using Trace = EventTrace::Kind;

template <class T>
std::optional<T> copy_question(const T* question) {
  if (!question) return {};
  return *question;
}

std::string stop_signal_name(int signal) {
  switch (signal) {
    case SIGSTOP: return "SIGSTOP";
    case SIGTSTP: return "SIGTSTP";
    case SIGTTIN: return "SIGTTIN";
    case SIGTTOU: return "SIGTTOU";
    default: return "signal " + std::to_string(signal);
  }
}

}  // namespace

SessionSnapshot::SessionSnapshot(std::string cwd) : status_("No open session"), cwd_(std::move(cwd)) {}

bool SessionSnapshot::changed_interaction_or_state(const SessionSnapshot* previous) const {
  const auto catalog_sequence = [](const SessionSnapshot& snapshot) {
    return snapshot.catalog_elicitation_ ? snapshot.catalog_elicitation_->sequence : 0;
  };
  return !previous || previous->target_ != target_ || previous->state_ != state_ ||
         previous->agent_stopped_ != agent_stopped_ || previous->cancel_timed_out_ != cancel_timed_out_ ||
         previous->permission_sequence_ != permission_sequence_ ||
         previous->elicitation_sequence() != elicitation_sequence() ||
         catalog_sequence(*previous) != catalog_sequence(*this);
}

SessionSnapshot::SessionSnapshot(SessionTarget target, std::uint64_t revision, const Session& session,
                                 const AgentCommand& command, bool catalog_only, bool agent_stopped,
                                 bool cancel_timed_out)
    : target_(target),
      revision_(revision),
      state_(session.state()),
      completed_turns_(session.completed_turns()),
      turn_timing_(session.turn_timing()),
      awaiting_first_prompt_(session.awaiting_first_prompt()),
      status_(agent_stopped      ? "Agent stopped"
              : cancel_timed_out ? "Cancel timed out"
                                 : session.status()),
      cwd_(session.cwd()),
      additional_directories_(session.load_target()
                                  ? session.load_target()->additional_directories.value_or(std::vector<std::string>{})
                                  : session.additional_directories()),
      needs_root_review_(!agent_stopped && session.needs_root_review()),
      attached_(!session.attached_id().empty()),
      shared_connection_(command.connection_mode == ConnectionMode::Shared),
      identity_(command.identity()),
      agent_(session.agent()),
      agent_label_(command.preset_name.value_or(agent_.empty() && !command.argv.empty()
                                                    ? std::filesystem::path(command.argv.front()).filename().string()
                                                    : agent_)),
      agent_name_(session.agent_name()),
      preset_name_(command.preset_name.value_or("")),
      session_id_(session.session_id()),
      has_saved_session_(!session_id_.empty() || session.load_target().has_value()),
      protocol_version_(session.protocol_version()),
      catalog_only_(catalog_only),
      agent_stopped_(agent_stopped),
      cancel_timed_out_(cancel_timed_out),
      can_submit_(!agent_stopped && session.can_submit()),
      can_cancel_(!agent_stopped && session.can_cancel()),
      can_delete_sessions_(session.can_delete_sessions()),
      can_set_title_(!agent_stopped && session.can_set_title()),
      can_reopen_sessions_(session.can_reopen_sessions()),
      can_authenticate_(session.can_authenticate()),
      supports_images_(session.supports_images()),
      pending_prompt_count_(session.pending_prompt_count()),
      background_(session.background()),
      commands_(session.commands()),
      auth_methods_(session.auth_methods()),
      config_options_(session.config_options()),
      plans_(session.plans()),
      context_usage_(session.context_usage()),
      session_cost_(session.session_cost()),
      session_metadata_(session.session_metadata()),
      permission_(copy_question(session.permission())),
      elicitation_(copy_question(session.elicitation())),
      catalog_elicitation_(copy_question(session.catalog_elicitation())),
      permission_sequence_(session.permission_sequence()) {
  if (!agent_stopped) cancellable_activities_ = session.cancellable_activities();
  unanswered_prompts_.reserve(session.unanswered_prompts().size());
  for (const auto& prompt : session.unanswered_prompts()) {
    unanswered_prompts_.push_back({prompt.number, prompt.session_id, prompt.text});
  }
}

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

void SessionManager::Impl::shutdown() {
  subscribe({});
  {
    std::lock_guard lock(queue_mutex_);
    stopping_ = true;
  }
  work_.notify_one();
  if (executor_.joinable()) executor_.join();
}

bool SessionManager::Impl::post(std::function<void()> operation) {
  {
    std::lock_guard lock(queue_mutex_);
    if (stopping_) return false;
    queue_.push_back(std::move(operation));
  }
  work_.notify_one();
  return true;
}

std::shared_ptr<SessionManager::Impl::Connection> SessionManager::Impl::make_connection(const AgentCommand& command,
                                                                                        bool catalog_only) {
  const auto generation = next_generation();
  auto connection = std::make_shared<Connection>(generation, command, prefer_v2_, catalog_only, deadlines_);
  connections_.emplace(generation, connection);
  return connection;
}

std::shared_ptr<SessionManager::Impl::Connection> SessionManager::Impl::find_shared_connection(
    const AgentIdentity& agent) const {
  for (auto it = connections_.rbegin(); it != connections_.rend(); ++it) {
    const auto& connection = it->second;
    if (connection->active && !connection->catalog_only && connection->identity == agent &&
        connection->command.connection_mode == ConnectionMode::Shared)
      return connection;
  }
  return {};
}

void SessionManager::Impl::wake_transport(ConnectionGeneration generation) {
  {
    std::lock_guard lock(queue_mutex_);
    if (!queued_transport_.insert(generation).second) return;
    transport_pending_.push_back(generation);
  }
  work_.notify_one();
}

void SessionManager::Impl::start_transport(Connection& connection) {
  const auto generation = connection.generation;
  connection.protocol.replace_transport(
      connection.command, [this, generation] { wake_transport(generation); }, protocol_log_path_, generation,
      &event_trace_);
  connection.active = true;
  connection.agent_stopped = false;
  connection.failure = DebugSnapshot::Failure::None;
  event_trace_.record(Trace::ConnectionStarted, 0, generation);
}

void SessionManager::Impl::stop_transport(Connection& connection) {
  if (connection.active) event_trace_.record(Trace::ConnectionEnded, 0, connection.generation);
  connection.active = false;
  connection.agent_stopped = false;
  auto batch = connection.protocol.stop_transport();
  apply_batch(connection, batch);
}

void SessionManager::Impl::retire_connection(Connection& connection) {
  if (connection.active) event_trace_.record(Trace::ConnectionEnded, 0, connection.generation);
  connection.active = false;
  // Child termination can take the whole TERM and KILL grace period. Joining the worker here would stall every
  // connection and the waiting UI command, so the reaper joins it. Late wakes find no generation and are ignored.
  reap(connection.identity, connection.protocol.release_transport());
  connections_.erase(connection.generation);
}

void SessionManager::Impl::reap(const AgentIdentity& agent, std::unique_ptr<StdioTransport> transport) {
  if (!transport) return;
  {
    std::lock_guard lock(reap_mutex_);
    reaping_.push_back({agent, std::move(transport)});
  }
  reap_work_.notify_one();
}

void SessionManager::Impl::run_reaper() {
  std::unique_lock lock(reap_mutex_);
  for (;;) {
    reap_work_.wait(lock, [this] { return reap_stopping_ || !reaping_.empty(); });
    if (reaping_.empty()) return;
    auto retiring = std::move(reaping_.front());
    reaping_.pop_front();
    reaping_now_ = retiring.agent;
    lock.unlock();
    retiring.transport.reset();
    lock.lock();
    reaping_now_.reset();
    reap_done_.notify_all();
  }
}

void SessionManager::Impl::await_retired(const AgentIdentity& agent) {
  // A retired child can still hold agent-side session state, such as a session lock or unflushed history, until it
  // exits. Loading, resuming, deleting or renaming a saved session for the same agent waits for those children. The
  // wait blocks the executor, so commands queued behind a conflicting operation wait too.
  std::unique_lock lock(reap_mutex_);
  for (;;) {
    if (const auto found = std::ranges::find(reaping_, agent, &Retiring::agent); found != reaping_.end()) {
      auto transport = std::move(found->transport);
      reaping_.erase(found);
      lock.unlock();
      transport.reset();
      lock.lock();
    } else if (reaping_now_ == agent) {
      reap_done_.wait(lock);
    } else {
      return;
    }
  }
}

void SessionManager::Impl::stop_reaper() {
  {
    std::lock_guard lock(reap_mutex_);
    reap_stopping_ = true;
  }
  reap_work_.notify_one();
  if (reaper_.joinable()) reaper_.join();
}

void SessionManager::Impl::drain(ConnectionGeneration generation, std::size_t limit) {
  const auto found = connections_.find(generation);
  if (found == connections_.end()) return;
  const auto connection = found->second;
  auto batch = connection->protocol.drain(limit);
  apply_batch(*connection, batch);
  if (!connection->active) {
    retire_connection(*connection);
  } else if (connection->command.connection_mode == ConnectionMode::PerSession && connection->opening) {
    const auto opening = buffers_.find(*connection->opening);
    if (opening == buffers_.end() || opening->second.session.state() == State::Failed) {
      retire_connection(*connection);
    }
  }
  if (connection->active && batch.more) wake_transport(connection->generation);
}

void SessionManager::Impl::apply_batch(Connection& connection, StdioTransport::Batch& batch) {
  for (const auto& message : batch.messages) {
    if (route(connection, message)) {
      // The generation is already failed. Later frames must not be routed or answered, and a trailing EOF or
      // job-control indication must not replace the protocol failure.
      publish_changed();
      return;
    }
    if (disconnect_after_reply_failure(connection)) {
      publish_changed();
      return;
    }
    if (connection.protocol.needs_v1_fallback() && connection.active) {
      event_trace_.record(Trace::ConnectionEnded, 0, connection.generation);
      connection.protocol.stop_transport();
      auto link = connections_.extract(connection.generation);
      connection.generation = next_generation();
      link.key() = connection.generation;
      connections_.insert(std::move(link));
      for (auto& [handle, buffer] : buffers_) {
        if (buffer.connection.get() != &connection) continue;
        buffer.target.generation = connection.generation;
        changed_.insert(handle);
      }
      auto& buffer = buffers_.at(*connection.opening);
      start_transport(connection);
      buffer.session.start_v1_fallback();
      batch.more = false;
      batch.disconnect_reason.clear();
      batch.job_control.reset();
      break;
    }
  }
  if (!batch.disconnect_reason.empty()) {
    disconnect(connection, std::move(batch.disconnect_reason), DebugSnapshot::Failure::Transport);
  } else if (batch.job_control && connection.active) {
    const int signal = batch.job_control->stop_signal;
    event_trace_.record(signal == 0 ? Trace::AgentContinued : Trace::AgentStopped, 0, connection.generation, signal);
    if (signal == 0 && connection.agent_stopped) {
      connection.protocol.extend_deadlines(Clock::now() - connection.stopped_at);
    } else if (signal != 0 && !connection.agent_stopped) {
      connection.stopped_at = Clock::now();
    }
    connection.agent_stopped = signal != 0;
    const auto message = signal == 0
                             ? "Agent continued."
                             : "Agent stopped by " + stop_signal_name(signal) +
                                   ". Use M-x restart-agent to recover (M-x restart-agent new for a fresh session).";
    for (auto& [handle, buffer] : buffers_) {
      if (buffer.connection.get() != &connection) continue;
      buffer.session.report(message);
      changed_.insert(handle);
    }
  }
  publish_changed();
}

bool SessionManager::Impl::disconnect_after_reply_failure(Connection& connection) {
  const auto failure = connection.protocol.reply_failure();
  if (!failure) return false;
  disconnect(connection, "Could not deliver a JSON-RPC reply. " + std::string(*failure),
             DebugSnapshot::Failure::Transport);
  return true;
}

void SessionManager::Impl::disconnect(Connection& connection, std::string reason, DebugSnapshot::Failure failure) {
  if (connection.active)
    event_trace_.record(Trace::ConnectionEnded, 0, connection.generation, static_cast<std::uint64_t>(failure));
  connection.active = false;
  connection.agent_stopped = false;
  connection.failure = failure;
  connection.opening.reset();
  const auto queued = std::exchange(connection.pending_opens, {});
  connection.remote_routes.clear();
  connection.inbound_routes.clear();
  connection.detached_ids.clear();
  if (connection.transition && connection.transition->kind == TransitionKind::Logout) connection.transition.reset();
  reason = "Agent connection " + std::to_string(connection.generation) + " · " + reason;
  for (auto& [handle, buffer] : buffers_) {
    if (buffer.connection.get() != &connection) continue;
    if (buffer.session.state() != State::Failed ||
        std::ranges::any_of(queued, [handle](const Open& open) { return open.handle == handle; })) {
      buffer.session.disconnected(reason);
    }
    buffer.close_requested = false;
    buffer.reopening_detached_id.reset();
    buffer.inbound_requests.clear();
    buffer.remote_id.clear();
    changed_.insert(handle);
  }
  for (auto& [handle, buffer] : buffers_) {
    if (buffer.connection.get() != &connection) continue;
    buffer.session.fail_pending_titles();
    share_title_changes(buffer);
    if (buffer.close_after_titles) publication_store_.remove(handle);
  }
  std::erase_if(buffers_, [&](const auto& item) {
    return item.second.connection.get() == &connection &&
           (item.second.abandoned_creation || item.second.close_after_titles);
  });
  connection.protocol.clear_pending();
}

bool SessionManager::Impl::route(Connection& connection, std::string_view line) {
  auto frame = connection.protocol.decode(line);
  if (frame.fatal) {
    disconnect(connection, std::move(frame.diagnostic), DebugSnapshot::Failure::Protocol);
    return true;
  }
  if (!frame.diagnostic.empty()) {
    report_connection(connection, std::move(frame.diagnostic));
  }
  if (!frame.message) return false;
  const auto& message = *frame.message;
  if (frame.request) {
    const auto correlation = std::get_if<std::int64_t>(&*message.id);
    event_trace_.record(message.error ? Trace::RpcError : Trace::RpcResponse, frame.request->owner,
                        connection.generation, correlation ? *correlation : 0, frame.request->method);
    route_response(connection, *frame.request, message);
  } else if (message.id) {
    route_request(connection, message);
  } else if (message.method == "session/update") {
    route_update(connection, message);
  } else {
    route_notification(connection, message);
  }
  return false;
}

SessionManager::Impl::Buffer* SessionManager::Impl::find_remote(const Connection& connection, std::string_view id) {
  const auto entry = connection.remote_routes.find(id);
  return entry == connection.remote_routes.end() ? nullptr : &buffers_.at(entry->second);
}

void SessionManager::Impl::route_response(Connection& connection, const acp::AgentConnection::PendingRpc& request,
                                          const rpc::Incoming& message) {
  const auto found = buffers_.find(request.owner);
  if (found == buffers_.end()) {
    if (connection.opening == request.owner) {
      connection.opening.reset();
      start_next_open(connection);
    }
    return;
  }
  auto& buffer = found->second;
  if (buffer.connection.get() != &connection) return;
  auto& session = buffer.session;
  if (!message.error && request.method == "session/new" && session.opening()) {
    const auto result = rpc::read<acp::wire::SessionId>(message.result.str);
    if (result && find_remote(connection, result->session_id)) {
      session.reject_open("The agent returned an already attached session ID.");
      if (connection.protocol.reply_failure()) return;
    }
  }
  session.apply(message);
  if (connection.protocol.reply_failure()) return;
  share_title_changes(buffer);
  if (buffer.close_after_titles && !session.has_pending_titles()) {
    remove_buffer(request.owner);
    return;
  }
  if (buffer.abandoned_creation) {
    update_routes(buffer);
    if (request.method != "session/close" && session.state() == State::Ready && session.can_close_remotely() &&
        session.close_session()) {
      if (connection.opening == request.owner) connection.opening.reset();
      start_next_open(connection);
    } else if (session.state() != State::SettingConfig && session.state() != State::ClosingSession) {
      if (connection.opening == request.owner) connection.opening.reset();
      remove_buffer(request.owner);
    }
    return;
  }
  if (buffer.close_requested && request.method == "session/close") {
    buffer.close_requested = false;
    if (session.state() == State::Closed) {
      remove_buffer(request.owner);
      return;
    }
  }
  if (request.method == "logout" && connection.transition && connection.transition->owner == request.owner)
    connection.transition.reset();
  if (buffer.reopening_detached_id && !session.opening() && session.state() != State::AuthenticationRequired) {
    if (session.attached_id().empty()) connection.detached_ids.insert(*buffer.reopening_detached_id);
    buffer.reopening_detached_id.reset();
  }
  update_routes(buffer);
  changed_.insert(request.owner);
  if (session.state() == State::Failed && connection.opening == request.owner &&
      (request.method == "initialize" || connection.catalog_only ||
       connection.command.connection_mode == ConnectionMode::PerSession)) {
    disconnect(connection, "The session could not be opened on this agent connection.", DebugSnapshot::Failure::Setup);
    retire_connection(connection);
    return;
  }
  if (connection.opening == request.owner && !session.opening() && session.state() != State::Authenticating &&
      session.state() != State::AuthenticationRequired && !connection.protocol.needs_v1_fallback()) {
    connection.opening.reset();
    start_next_open(connection);
  }
}

void SessionManager::Impl::share_title_changes(Buffer& buffer) {
  for (auto& change : buffer.session.take_title_changes()) {
    const auto& target = change.target;
    // Like saved-session matching, a session ID identifies the same session on one connection or in one directory.
    // An unknown directory is ambiguous across connections.
    const auto same_session = [&](std::string_view id, std::string_view cwd, const Connection* connection) {
      return id == target.session_id &&
             (connection == buffer.connection.get() || (!target.cwd.empty() && cwd == target.cwd));
    };
    for (auto& [handle, candidate] : buffers_) {
      if (!change.title || handle == buffer.target.handle || candidate.identity != buffer.identity) continue;
      const auto* connection = candidate.connection.get();
      const auto& opening = candidate.session.load_target();
      if (same_session(candidate.session.session_id(), candidate.session.cwd(), connection) ||
          (opening && same_session(opening->session_id, opening->cwd, connection))) {
        candidate.session.apply_title(target.session_id, *change.title);
        changed_.insert(handle);
      }
    }
    // A queued open replaces the buffer's target with its own saved record when it starts.
    for (const auto& [generation, connection] : connections_) {
      if (!change.title || connection->identity != buffer.identity) continue;
      for (auto& queued : connection->pending_opens) {
        if (queued.saved && same_session(queued.saved->session_id, queued.saved->cwd, connection.get()))
          queued.saved->title = *change.title;
      }
    }
    publication_store_.publish_title_change({buffer.identity, std::move(change)});
  }
}

void SessionManager::Impl::route_update(Connection& connection, const rpc::Incoming& message) {
  auto update = rpc::read<acp::SessionUpdate>(message.params.str);
  if (!update || update->session_id.empty() || update->update.str.empty()) {
    if (!connection.protocol.use_v2()) {
      report_connection(connection, "Invalid session/update notification");
    }
    return;
  }
  if (connection.detached_ids.contains(update->session_id)) return;
  if (auto* buffer = find_remote(connection, update->session_id)) {
    buffer->session.apply_update(*update);
    changed_.insert(buffer->target.handle);
    return;
  }
  for (auto& [handle, buffer] : buffers_) {
    if (buffer.connection.get() == &connection && !buffer.remote_id.empty() &&
        buffer.session.owns_subagent(update->session_id)) {
      buffer.session.apply_update(*update);
      changed_.insert(handle);
      return;
    }
  }
  if (!connection.opening) return;
  const auto candidate = buffers_.find(*connection.opening);
  if (candidate != buffers_.end() && candidate->second.session.opening() &&
      !candidate->second.session.stage_open_update(std::move(*update))) {
    update_routes(candidate->second);
    changed_.insert(candidate->first);
  }
}

void SessionManager::Impl::route_request(Connection& connection, const rpc::Incoming& message) {
  const auto& id = *message.id;
  if (connection.inbound_routes.contains(id)) return;
  const auto address = rpc::read<acp::wire::RequestAddress>(message.params.str);
  Buffer* buffer = nullptr;
  if (address && address->session_id) {
    buffer = find_remote(connection, *address->session_id);
    if (!buffer && connection.opening) {
      const auto candidate = buffers_.find(*connection.opening);
      if (candidate != buffers_.end() && !address->session_id->empty() &&
          candidate->second.session.opening_id() == *address->session_id) {
        buffer = &candidate->second;
      }
    }
  } else if (address && address->request_id && message.method == "elicitation/create") {
    if (const auto* parent = connection.protocol.pending(*address->request_id)) {
      const auto found = buffers_.find(parent->owner);
      if (found != buffers_.end()) buffer = &found->second;
    }
  }
  if (!buffer) {
    const bool recognized = message.method == "session/request_permission" || message.method == "elicitation/create";
    const bool detached = address && address->session_id && connection.detached_ids.contains(*address->session_id);
    const auto error = detached && recognized ? rpc::Error{-32800, "The session is detached"}
                       : recognized           ? rpc::Error{-32602, "Invalid session or request scope"}
                                              : rpc::Error{-32601, "Method not supported"};
    connection.protocol.send_reply(rpc::ErrorResponse{.id = id, .error = error});
    return;
  }
  if (message.method)
    event_trace_.record(Trace::AgentRequest, buffer->target.handle, connection.generation, 0, *message.method);
  buffer->session.apply(message);
  update_routes(*buffer);
  changed_.insert(buffer->target.handle);
}

void SessionManager::Impl::route_notification(Connection& connection, const rpc::Incoming& message) {
  if (message.method == "$/cancel_request") {
    const auto address = rpc::read<acp::wire::RequestAddress>(message.params.str);
    if (!address || !address->request_id) return;
    const auto owner = connection.inbound_routes.find(*address->request_id);
    if (owner == connection.inbound_routes.end()) return;
    auto& buffer = buffers_.at(owner->second);
    buffer.session.apply(message);
    update_routes(buffer);
    changed_.insert(buffer.target.handle);
  } else if (message.method == "elicitation/complete") {
    const auto complete = rpc::read<acp::wire::ElicitationComplete>(message.params.str);
    if (!complete) return;
    for (auto& [handle, buffer] : buffers_) {
      if (buffer.connection.get() == &connection && buffer.session.has_url_elicitation(complete->elicitation_id)) {
        buffer.session.apply(message);
        changed_.insert(handle);
        return;
      }
    }
  }
}

void SessionManager::Impl::update_routes(Buffer& buffer) {
  auto& connection = *buffer.connection;
  const auto handle = buffer.target.handle;
  const auto id = buffer.session.attached_id();
  if (id != buffer.remote_id) {
    if (!buffer.remote_id.empty()) connection.remote_routes.erase(buffer.remote_id);
    buffer.remote_id = id;
    if (!id.empty() && connection.active) connection.remote_routes.try_emplace(buffer.remote_id, handle);
  }
  auto inbound = buffer.session.inbound_requests();
  if (inbound != buffer.inbound_requests) {
    for (const auto& request_id : buffer.inbound_requests) connection.inbound_routes.erase(request_id);
    for (const auto& request_id : inbound) connection.inbound_routes.try_emplace(request_id, handle);
    buffer.inbound_requests = std::move(inbound);
  }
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

void SessionManager::Impl::publish_changed() {
  for (const auto handle : std::exchange(changed_, {})) {
    if (auto buffer = buffers_.find(handle); buffer != buffers_.end()) publish(buffer->second);
  }
}

std::expected<bool, std::string> SessionManager::Impl::submit_prompt(SessionTarget target, std::string prompt,
                                                                     std::span<const acp::Content> attachments) {
  return execute(target,
                 [prompt = std::move(prompt), attachments](Buffer& buffer) mutable -> std::expected<bool, std::string> {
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

std::expected<SessionHandle, std::string> SessionManager::Impl::open(SessionTarget invoking, std::string cwd,
                                                                     std::optional<acp::SessionInfo> saved,
                                                                     SessionOpenOptions options) {
  if (saved && options.roots) saved->additional_directories = std::exchange(options.roots, std::nullopt);
  if (!invoking.handle) {
    return dispatch([this, cwd = std::move(cwd), saved = std::move(saved), options = std::move(options)]() mutable {
      return reserve_open(command_, std::move(cwd), std::move(saved), std::move(options));
    });
  }
  return execute(invoking, [this, cwd = std::move(cwd), saved = std::move(saved),
                            options = std::move(options)](Buffer& buffer) mutable {
    const auto& command = command_.identity() == buffer.identity ? command_ : buffer.connection->command;
    return reserve_open(command, std::move(cwd), std::move(saved), std::move(options));
  });
}

std::expected<SessionHandle, std::string> SessionManager::Impl::reserve_open(const AgentCommand& command,
                                                                             std::string cwd,
                                                                             std::optional<acp::SessionInfo> saved,
                                                                             SessionOpenOptions options) {
  if (saved && saved->session_id.empty()) return std::unexpected("A saved session ID is required.");
  const auto agent = command.identity();
  auto connection = command.connection_mode == ConnectionMode::Shared ? find_shared_connection(agent) : nullptr;
  if (saved) {
    if (const auto existing = find_saved_buffer(agent, *saved, connection.get())) return *existing;
  }
  if (connection && connection->transition) return std::unexpected("The agent connection is changing.");
  const auto handle = next_handle();
  std::map<rpc::Id, acp::TitleTarget> promoted_titles;
  if (!connection) {
    for (auto it = buffers_.begin(); it != buffers_.end(); ++it) {
      auto& catalog = it->second;
      if (!catalog.connection->catalog_only || catalog.identity != agent) continue;
      if (!catalog.connection->active || catalog.session.state() != State::Closed || catalog.connection->transition)
        return std::unexpected("Wait for the agent to initialize and finish signing in.");
      catalog.session.cancel_catalog();
      connection = catalog.connection;
      // The new buffer receives the catalog's title replies before the catalog buffer is removed.
      promoted_titles = catalog.session.take_pending_titles();
      connection->protocol.reassign_pending(it->first, handle);
      remove_buffer(it->first, true);
      connection->catalog_only = false;
      break;
    }
  }
  if (!connection) return open_on_new_connection(command, std::move(cwd), saved, std::move(options));
  auto& buffer = buffers_.try_emplace(handle, handle, connection, std::move(cwd), std::string{}).first->second;
  buffer.session.adopt_pending_titles(std::move(promoted_titles));
  if (options.review_settings && !saved) buffer.session.review_new_session();
  if (saved)
    buffer.session.prepare_reopen(connection->protocol, *saved, command, std::move(options.system_prompt));
  else
    buffer.session.configure_system_prompt(command, std::move(options.system_prompt));
  if (options.roots) buffer.session.configure_workspace_roots(std::move(*options.roots));
  connection->pending_opens.push_back({handle, std::move(saved)});
  publish(buffer);
  start_next_open(*connection);
  return handle;
}

void SessionManager::Impl::start_open(Buffer& buffer, bool terminal_auth) {
  auto& connection = *buffer.connection;
  if (buffer.session.load_target()) await_retired(connection.identity);
  connection.opening = buffer.target.handle;
  start_transport(connection);
  buffer.session.start(terminal_auth);
}

SessionHandle SessionManager::Impl::open_on_new_connection(const AgentCommand& command, std::string cwd,
                                                           const std::optional<acp::SessionInfo>& saved,
                                                           SessionOpenOptions options) {
  auto connection = make_connection(command);
  const auto handle = next_handle();
  auto& buffer = buffers_.try_emplace(handle, handle, connection, std::move(cwd), std::string{}).first->second;
  if (options.review_settings && !saved) buffer.session.review_new_session();
  if (saved)
    buffer.session.prepare_reopen(connection->protocol, *saved, command, std::move(options.system_prompt));
  else
    buffer.session.configure_system_prompt(command, std::move(options.system_prompt));
  if (options.roots) buffer.session.configure_workspace_roots(std::move(*options.roots));
  start_open(buffer, terminal_auth_);
  publish(buffer);
  return handle;
}

std::expected<void, std::string> SessionManager::Impl::complete_root_review(
    SessionTarget target, std::optional<std::vector<std::string>> roots) {
  return execute(target, [this, roots = std::move(roots)](Buffer& buffer) mutable -> std::expected<void, std::string> {
    auto& connection = *buffer.connection;
    if (!buffer.session.complete_root_review(std::move(roots))) {
      return std::unexpected("This session is no longer waiting for workspace roots.");
    }
    if (!buffer.session.opening() && connection.opening == buffer.target.handle) {
      if (buffer.reopening_detached_id) {
        connection.detached_ids.insert(*buffer.reopening_detached_id);
        buffer.reopening_detached_id.reset();
      }
      connection.opening.reset();
      start_next_open(connection);
    }
    return {};
  });
}

std::optional<SessionHandle> SessionManager::Impl::find_saved_buffer(const AgentIdentity& agent,
                                                                     const acp::SessionInfo& saved,
                                                                     const Connection* shared,
                                                                     SessionHandle except) const {
  const auto matches = [&](std::string_view id, std::string_view cwd, const Connection* connection) {
    return id == saved.session_id && (connection == shared || saved.cwd.empty() || saved.cwd == cwd);
  };
  for (const auto& [handle, buffer] : buffers_) {
    const auto* connection = buffer.connection.get();
    if (handle == except || buffer.identity != agent || connection->catalog_only || !connection->active) continue;
    if (matches(buffer.session.attached_id(), buffer.session.cwd(), connection)) return handle;
    const auto* reserved = buffer.session.reserved_session();
    if (reserved && matches(reserved->session_id, reserved->cwd, connection)) return handle;
  }
  for (const auto& [generation, connection] : connections_) {
    if (connection->identity != agent) continue;
    for (const auto& queued : connection->pending_opens) {
      if (queued.handle != except && queued.saved &&
          matches(queued.saved->session_id, queued.saved->cwd, connection.get())) {
        return queued.handle;
      }
    }
  }
  return {};
}

void SessionManager::Impl::start_next_open(Connection& connection) {
  while (connection.active && !connection.opening && !connection.pending_opens.empty()) {
    auto open = std::move(connection.pending_opens.front());
    connection.pending_opens.pop_front();
    auto& buffer = buffers_.at(open.handle);
    if (open.saved && find_remote(connection, open.saved->session_id)) {
      buffer.session.reject_open("The saved session became attached while this open was queued.");
      publish(buffer);
      continue;
    }
    if (open.saved) await_retired(connection.identity);
    if (open.saved && connection.detached_ids.erase(open.saved->session_id)) {
      buffer.reopening_detached_id = open.saved->session_id;
    }
    if (open.retaining_buffer)
      buffer.session.prepare_reopen(connection.protocol, *open.saved, connection.command,
                                    std::move(open.system_prompt));
    buffer.session.begin_open(std::move(open.saved));
    if (buffer.session.opening()) {
      connection.opening = open.handle;
    } else if (buffer.reopening_detached_id) {
      connection.detached_ids.insert(*buffer.reopening_detached_id);
      buffer.reopening_detached_id.reset();
    }
    publish(buffer);
  }
}

SessionManager::Impl::Clock::time_point SessionManager::Impl::next_cancellation(const Connection& connection) const {
  auto deadline = Clock::time_point::max();
  for (const auto& [handle, buffer] : buffers_) {
    if (buffer.connection.get() == &connection && buffer.cancel_deadline) {
      deadline = std::min(deadline, *buffer.cancel_deadline);
    }
  }
  return deadline;
}

SessionManager::Impl::Clock::time_point SessionManager::Impl::next_deadline() const {
  auto deadline = Clock::time_point::max();
  for (const auto& [generation, connection] : connections_) {
    if (!connection->active || connection->agent_stopped) continue;
    deadline = std::min({deadline, connection->protocol.next_deadline(), next_cancellation(*connection)});
  }
  return deadline;
}

void SessionManager::Impl::expire_deadlines() {
  const auto now = Clock::now();
  std::vector<ConnectionGeneration> due;
  for (const auto& [generation, connection] : connections_) {
    if (connection->active && !connection->agent_stopped &&
        std::min(connection->protocol.next_deadline(), next_cancellation(*connection)) <= now) {
      due.push_back(generation);
    }
  }
  for (const auto generation : due) {
    // A response may already be waiting behind other frames received by the transport.
    drain(generation, std::numeric_limits<std::size_t>::max());
    const auto found = connections_.find(generation);
    if (found == connections_.end() || !found->second->active || found->second->agent_stopped) continue;
    const auto connection = found->second;
    while (connection->active) {
      auto expired = connection->protocol.take_expired_request(now);
      if (!expired) break;
      auto& [id, request] = *expired;
      event_trace_.record(Trace::RpcTimeout, request.owner, generation, std::get<std::int64_t>(id), request.method);
      auto reason = "No response to " + request.method + " before its deadline.";
      if (request.method == "session/list" || request.method == "session/options" ||
          request.method == "session/set_title") {
        // Read-only queries and title changes can fail without disconnecting other sessions. A late title change
        // remains visible through later listings.
        route_response(*connection, request,
                       rpc::Incoming{.jsonrpc = "2.0", .id = id, .method = {}, .params = {}, .result = {},
                                     .error = rpc::Error{.code = -32001, .message = std::move(reason)}});
        if (disconnect_after_reply_failure(*connection)) retire_connection(*connection);
      } else {
        // The remote state is uncertain after a control request times out.
        disconnect(*connection, reason + " Use M-x restart-agent to recover.", DebugSnapshot::Failure::Timeout);
        retire_connection(*connection);
      }
    }
    for (auto& [handle, buffer] : buffers_) {
      if (!connection->active || buffer.connection != connection || !buffer.cancel_deadline ||
          *buffer.cancel_deadline > now) continue;
      buffer.cancel_deadline.reset();
      buffer.cancel_timed_out = true;
      event_trace_.record(Trace::CancelTimeout, handle, generation);
      buffer.session.report("The agent did not finish cancelling. Use M-x restart-agent force to recover.");
      changed_.insert(handle);
    }
  }
  publish_changed();
}

void SessionManager::Impl::run() {
  for (;;) {
    std::function<void()> operation;
    std::optional<ConnectionGeneration> transport;
    {
      std::unique_lock lock(queue_mutex_);
      const auto ready = [&] { return stopping_ || !transport_pending_.empty() || !queue_.empty(); };
      const auto deadline = next_deadline();
      if (deadline == Clock::time_point::max())
        work_.wait(lock, ready);
      else
        work_.wait_until(lock, deadline, ready);
      if (queue_.empty() && stopping_) break;
      if (!transport_pending_.empty()) {
        transport = transport_pending_.front();
        transport_pending_.pop_front();
        queued_transport_.erase(*transport);
      }
      if (!queue_.empty()) {
        operation = std::move(queue_.front());
        queue_.pop_front();
      }
    }
    if (transport) drain(*transport);
    if (operation) {
      event_trace_.record(Trace::Dispatch);
      operation();
    }
    if (next_deadline() <= Clock::now()) expire_deadlines();
  }
  for (const auto& [generation, connection] : std::exchange(connections_, {})) stop_transport(*connection);
  stop_reaper();
}

void SessionManager::Impl::publish(Buffer& buffer) {
  // A send failure can settle title requests outside response routing.
  share_title_changes(buffer);
  if (buffer.abandoned_creation) return;
  if (buffer.session.state() != State::Cancelling) {
    buffer.cancel_deadline.reset();
    buffer.cancel_timed_out = false;
  } else if (buffer.connection->agent_stopped) {
    buffer.cancel_deadline.reset();
  } else if (!buffer.cancel_deadline && !buffer.cancel_timed_out) {
    buffer.cancel_deadline = Clock::now() + deadlines_.cancellation;
  }
  Publication next{.snapshot = std::make_shared<SessionSnapshot>(
                       buffer.target, ++revision_, buffer.session, buffer.connection->command,
                       buffer.connection->catalog_only, buffer.connection->agent_stopped, buffer.cancel_timed_out),
                   .events = buffer.session.take_events(),
                   .reset_transcript = std::exchange(buffer.transcript_epoch, buffer.session.transcript_epoch()) !=
                                       buffer.session.transcript_epoch(),
                   .catalog_reply = buffer.session.take_catalog_reply(),
                   .deleted_session = buffer.session.take_deleted_session()};
  if (buffer.reset_after_open && !buffer.session.session_id().empty()) {
    next.reset_transcript |= *buffer.reset_after_open || buffer.session.replays_session_history();
    buffer.reset_after_open.reset();
  }
  publication_store_.publish(buffer.target.handle, std::move(next), event_trace_);
}

void SessionManager::Impl::subscribe(std::function<void()> wake) { publication_store_.subscribe(std::move(wake)); }

bool SessionManager::Impl::request_debug_snapshot(SessionHandle active, std::uint64_t request) {
  const auto requested = Clock::now();
  {
    const std::unique_lock lock(queue_mutex_, std::try_to_lock);
    if (!lock || stopping_ || !publication_store_.try_claim_debug_request()) return false;
    queue_.emplace_back([this, active, request, requested] {
      publication_store_.publish_debug(collect_debug_snapshot(active, request, requested));
    });
  }
  work_.notify_one();
  return true;
}

SessionDebugSnapshot SessionManager::Impl::collect_debug_snapshot(SessionHandle active, std::uint64_t request,
                                                                  Clock::time_point requested) {
  constexpr std::size_t MAX_BUFFERS = 8;
  const auto now = Clock::now();
  DebugSnapshot snapshot{.request = request,
                         .collection_delay = std::chrono::duration_cast<std::chrono::milliseconds>(now - requested),
                         .buffer_count = buffers_.size(),
                         .connection_count = connections_.size()};
  {
    const std::unique_lock lock(queue_mutex_, std::try_to_lock);
    if (lock) snapshot.manager_queues = DebugSnapshot::ManagerQueues{queue_.size(), transport_pending_.size()};
  }
  const auto add_buffer = [&](const Buffer& buffer) {
    snapshot.buffers.push_back({buffer.target, buffer.session.state(), buffer.connection->catalog_only});
  };
  if (const auto focused = buffers_.find(active); focused != buffers_.end()) {
    const auto& buffer = focused->second;
    auto& connection = *buffer.connection;
    add_buffer(buffer);
    snapshot.active_connection = DebugSnapshot::ConnectionInfo{
        connection.generation, buffer.session.protocol_version(), connection.active, connection.agent_stopped,
        connection.transition.has_value(), buffer.cancel_timed_out, connection.failure, connection.pending_opens.size(),
        connection.inbound_routes.size(), connection.protocol.request_stats(now), connection.protocol.try_queue_stats()};
  }
  for (const auto& [handle, buffer] : buffers_) {
    if (snapshot.buffers.size() == MAX_BUFFERS) break;
    if (handle != active) add_buffer(buffer);
  }
  return snapshot;
}

std::optional<SessionDebugSnapshot> SessionManager::Impl::take_debug_snapshot() {
  return publication_store_.take_debug_snapshot();
}

SessionPublication SessionManager::Impl::read(SessionHandle handle) {
  return publication_store_.read(handle ? handle : primary_handle_);
}

std::map<SessionHandle, SessionPublication> SessionManager::Impl::read_all() { return publication_store_.read_all(); }

std::shared_ptr<const SessionSnapshot> SessionManager::Impl::snapshot(SessionHandle handle) const {
  return publication_store_.snapshot(handle ? handle : primary_handle_);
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
                                                               std::span<const acp::Content> attachments) {
  return impl_->submit_prompt(target, std::move(prompt), attachments);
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

}  // namespace mitten
