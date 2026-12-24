// The single-writer executor: posted commands, transport wakes, deadlines, transport start and retirement, and the
// reaper that ends retired children off the executor thread.
#include <signal.h>

#include <algorithm>
#include <limits>
#include <utility>

#include "session_manager_impl.hpp"

namespace mitten {
namespace {

using State = acp::Session::State;
using Trace = EventTrace::Kind;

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

void SessionManager::Impl::wake_transport(ConnectionGeneration generation) {
  {
    std::lock_guard lock(queue_mutex_);
    if (!transport_pending_.push(generation)) return;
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
      const bool configuring = request.method == "session/set_config_option";
      if (configuring) reason += " The agent may still apply the change.";
      if (configuring || request.method == "session/list" || request.method == "session/options" ||
          request.method == "session/set_title" || request.method == "quota/status") {
        // Read-only queries, title changes, and configuration changes can fail without disconnecting other sessions.
        // A late title change remains visible through later listings.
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
      transport = transport_pending_.pop();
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

}  // namespace mitten
