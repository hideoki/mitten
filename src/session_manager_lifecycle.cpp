// Connection selection, open reservations and the open queue, disconnection, buffer removal, and the operations that
// close, restart, reopen, authenticate or otherwise change a buffer's connection.
#include <algorithm>
#include <utility>

#include "session_manager_impl.hpp"

namespace mitten {
namespace {

using acp::Session;
using State = Session::State;
using Trace = EventTrace::Kind;

}  // namespace

acp::SessionInfo SessionManager::Impl::saved_info(const Session& session) {
  return {std::string(session.session_id()), std::string(session.cwd()), session.session_metadata().title,
          session.session_metadata().updated_at, session.additional_directories()};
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

std::optional<std::string> SessionManager::Impl::busy_buffer(const Buffer& invoking) const {
  const auto& connection = *invoking.connection;
  if (!connection.active) return {};
  for (const auto& [handle, buffer] : buffers_) {
    if (buffer.connection != invoking.connection) continue;
    const auto& session = buffer.session;
    if (session.has_pending_work() || (connection.opening == handle && handle != invoking.target.handle)) {
      const auto name = session.session_id().empty() ? session.cwd() : session.session_id();
      return "Session '" + std::string(name) + "' has active work or a pending interaction.";
    }
  }
  return {};
}

void SessionManager::Impl::remove_buffer(SessionHandle handle, bool retain_connection) {
  const auto found = buffers_.find(handle);
  auto& buffer = found->second;
  const auto connection = buffer.connection;
  std::erase_if(connection->pending_opens, [handle](const Open& open) { return open.handle == handle; });
  if (!buffer.remote_id.empty()) {
    if (connection->active) connection->detached_ids.insert(buffer.remote_id);
    connection->remote_routes.erase(buffer.remote_id);
  }
  for (const auto& request : buffer.inbound_requests) connection->inbound_routes.erase(request);
  // AuthenticationRequired follows a completed handshake response. Other abandoned handshakes
  // keep their reservation until the outstanding response arrives.
  if (connection->opening == handle &&
      (buffer.session.state() == State::AuthenticationRequired || buffer.session.state() == State::ReviewingOptions)) {
    connection->opening.reset();
  }
  if (buffer.reopening_detached_id && connection->active) {
    connection->detached_ids.insert(*buffer.reopening_detached_id);
  }
  if (connection->opening != handle) connection->protocol.clear_pending(handle);
  buffers_.erase(found);
  if (!retain_connection &&
      (connection->catalog_only || connection->command.connection_mode == ConnectionMode::PerSession)) {
    retire_connection(*connection);
  } else {
    start_next_open(*connection);
  }
  publication_store_.remove(handle);
}

std::expected<void, std::string> SessionManager::Impl::cancel_creation(SessionTarget target) {
  return execute(target, [this](Buffer& buffer) -> std::expected<void, std::string> {
    const auto handle = buffer.target.handle;
    auto& session = buffer.session;
    if (!session.reviewing_creation()) return std::unexpected("The session setup has changed.");
    if (session.state() == State::CreatingSession || session.state() == State::SettingConfig ||
        (session.state() == State::Ready && session.can_close_remotely() && session.close_session())) {
      buffer.abandoned_creation = true;
      publication_store_.remove(handle);
    } else {
      remove_buffer(handle);
    }
    return {};
  });
}

std::expected<void, std::string> SessionManager::Impl::close(SessionTarget target) {
  return execute(target, [this](Buffer& buffer) -> std::expected<void, std::string> {
    if (buffer.session.has_pending_work()) return std::unexpected("Wait until this session is idle to close it.");
    // Closing removes the owner of the title reply. A rename does not block prompts or other turn work.
    if (buffer.session.has_pending_titles()) return std::unexpected("Wait for the session rename to finish.");
    if (!buffer.remote_id.empty() && buffer.connection->active && buffer.session.can_close_remotely() &&
        buffer.session.state() == State::Ready) {
      if (!buffer.session.close_session()) return std::unexpected("Could not close the session.");
      buffer.close_requested = true;
    } else {
      remove_buffer(buffer.target.handle);
    }
    return {};
  });
}

std::expected<bool, std::string> SessionManager::Impl::delete_history(SessionTarget target, std::string id) {
  return execute(target, [this, id = std::move(id)](Buffer& buffer) -> std::expected<bool, std::string> {
    for (const auto& [handle, candidate] : buffers_) {
      const auto* reserved = candidate.session.reserved_session();
      if (candidate.identity == buffer.identity &&
          (candidate.session.session_id() == id || (reserved && reserved->session_id == id))) {
        return std::unexpected("Close this open buffer before deleting its saved history.");
      }
    }
    for (const auto& [generation, connection] : connections_) {
      if (connection->identity != buffer.identity) continue;
      for (const auto& candidate : connection->pending_opens) {
        if (candidate.saved && candidate.saved->session_id == id) {
          return std::unexpected("Wait for the pending open to finish before deleting its saved history.");
        }
      }
    }
    // A retired child of this agent may still be writing this history.
    await_retired(buffer.identity);
    return buffer.session.delete_session(id);
  });
}

std::expected<bool, std::string> SessionManager::Impl::set_title(SessionTarget target, acp::TitleTarget title_target,
                                                                 std::string title) {
  return execute(
      target,
      [this, title_target = std::move(title_target),
       title = std::move(title)](Buffer& buffer) mutable -> std::expected<bool, std::string> {
        // Replies from different connections can arrive in any order, so one rename per session keeps the last
        // confirmed title.
        for (const auto& [handle, candidate] : buffers_) {
          if (candidate.identity == buffer.identity && candidate.session.has_pending_title(title_target.session_id))
            return std::unexpected("Wait for the current rename of this session to finish.");
        }
        // Renaming saved history can race a retired child that still writes it. The invoking buffer's own live
        // session belongs to its current child.
        if (title_target.session_id != buffer.session.session_id()) await_retired(buffer.identity);
        return buffer.session.set_title(std::move(title_target), std::move(title));
      });
}

void SessionManager::Impl::bind_buffer(Buffer& buffer, std::shared_ptr<Connection> connection) {
  buffer.remote_id.clear();
  buffer.inbound_requests.clear();
  buffer.target.generation = connection->generation;
  buffer.session.bind_connection(connection->protocol);
  buffer.connection = std::move(connection);
}

std::expected<SessionHandle, std::string> SessionManager::Impl::restart(SessionTarget target, AgentCommand command,
                                                                        RestartMode mode, bool terminal_auth,
                                                                        bool force) {
  if (command.argv.empty() || command.argv.front().empty()) return std::unexpected("The agent command is empty.");
  if (!target.handle) {
    return dispatch(
        [this, command = std::move(command), terminal_auth]() mutable -> std::expected<SessionHandle, std::string> {
          if (const auto previous = find_shared_connection(command_.identity());
              previous &&
              std::ranges::none_of(buffers_, [&](const auto& entry) { return entry.second.connection == previous; })) {
            retire_connection(*previous);
          }
          for (auto it = buffers_.begin(); it != buffers_.end();) {
            const auto candidate = it++;
            if (candidate->second.connection->catalog_only) remove_buffer(candidate->first);
          }
          command_ = std::move(command);
          terminal_auth_ = terminal_auth;
          return open_on_new_connection(command_, startup_cwd_);
        });
  }
  return execute(
      target,
      [this, command = std::move(command), mode, force,
       terminal_auth](Buffer& buffer) mutable -> std::expected<SessionHandle, std::string> {
        const bool interrupting = force || buffer.connection->agent_stopped;
        if (!interrupting) {
          if (auto busy = busy_buffer(buffer)) {
            return std::unexpected(*busy + " Use M-x restart-agent force to interrupt this connection.");
          }
        }
        auto& session = buffer.session;
        std::optional<acp::SessionInfo> saved;
        if (mode == RestartMode::Reopen) {
          saved = session.load_target();
          if (!saved && !session.session_id().empty()) saved = saved_info(session);
        }
        if (saved) {
          if (command.identity() != buffer.identity) {
            return std::unexpected("Start a new session to use a different agent identity.");
          }
          if (find_saved_buffer(buffer.identity, *saved, nullptr, buffer.target.handle)) {
            return std::unexpected("This saved session is already open or opening in another buffer.");
          }
          const bool reopening_live = interrupting && !session.session_id().empty() && buffer.connection->active;
          if ((session.state() == State::Ready || reopening_live) && !session.can_reopen_sessions()) {
            return std::unexpected(force
                ? "This agent does not support reopening sessions. Use M-x restart-agent force new."
                : "This agent does not support reopening sessions. Use M-x restart-agent new.");
          }
        }
        std::string cwd(session.cwd());
        const auto previous = buffer.connection;
        if (!interrupting) stop_transport(*previous);
        disconnect(*previous, "The agent connection restarted. Use M-x reopen-session to reconnect this buffer.");
        retire_connection(*previous);
        command_ = std::move(command);
        terminal_auth_ = terminal_auth;
        auto handle = buffer.target.handle;
        if (!saved) {
          handle = open_on_new_connection(command_, std::move(cwd));
        } else {
          auto connection = make_connection(command_);
          bind_buffer(buffer, connection);
          buffer.session.prepare_reopen(connection->protocol, *saved, connection->command, {}, true);
          start_open(buffer, terminal_auth);
        }
        publish_changed();
        return handle;
      },
      force ? TransitionAccess::ForceRestart : TransitionAccess::RestartStopped);
}

std::expected<void, std::string> SessionManager::Impl::reopen(SessionTarget target, bool terminal_auth,
                                                              SessionOpenOptions options) {
  return execute(
      target,
      [this, terminal_auth, options = std::move(options)](Buffer& buffer) mutable -> std::expected<void, std::string> {
        if (buffer.session.state() != State::Failed ||
            (buffer.session.session_id().empty() && !buffer.session.load_target())) {
          return std::unexpected("This buffer has no disconnected saved session to reopen.");
        }
        const auto previous = buffer.connection;
        if (previous->active && (previous->opening == buffer.target.handle ||
                                 std::ranges::any_of(previous->pending_opens, [&](const Open& open) {
                                   return open.handle == buffer.target.handle;
                                 })))
          return std::unexpected("This buffer is already reopening.");
        const auto& command = buffer.identity == command_.identity() ? command_ : previous->command;
        auto saved = buffer.session.load_target().value_or(saved_info(buffer.session));
        if (options.roots) saved.additional_directories = std::move(options.roots);
        auto connection =
            command.connection_mode == ConnectionMode::Shared ? find_shared_connection(buffer.identity) : nullptr;
        if (find_saved_buffer(buffer.identity, saved, connection.get(), buffer.target.handle)) {
          return std::unexpected("This saved session is already open or opening in another buffer.");
        }
        if (connection) {
          if (connection->transition) return std::unexpected("The agent connection is changing.");
          bind_buffer(buffer, connection);
          connection->pending_opens.push_back(
              {buffer.target.handle, std::move(saved), true, std::move(options.system_prompt)});
          start_next_open(*connection);
        } else {
          connection = make_connection(command);
          bind_buffer(buffer, connection);
          buffer.session.prepare_reopen(connection->protocol, saved, command, std::move(options.system_prompt));
          start_open(buffer, terminal_auth);
        }
        return {};
      });
}

std::expected<AgentCommand, std::string> SessionManager::Impl::connection_command(SessionTarget target) {
  return dispatch([this, target]() -> std::expected<AgentCommand, std::string> {
    const auto found = buffers_.find(target.handle);
    if (found == buffers_.end() || found->second.target != target) return AgentCommand{};
    return found->second.connection->command;
  });
}

std::expected<SessionTarget, std::string> SessionManager::Impl::open_catalog(SessionTarget invoking, std::string cwd) {
  return dispatch([this, invoking, cwd = std::move(cwd)]() mutable -> std::expected<SessionTarget, std::string> {
    const auto origin = buffers_.find(invoking.handle);
    if (invoking.handle && (origin == buffers_.end() || origin->second.target != invoking)) {
      return std::unexpected("The session connection changed.");
    }
    const auto& command = origin != buffers_.end() && origin->second.identity != command_.identity()
                              ? origin->second.connection->command
                              : command_;
    const auto usable = [&](const Buffer& buffer) {
      return !buffer.abandoned_creation && !buffer.close_requested && buffer.connection->active &&
             !buffer.remote_id.empty() && buffer.identity == command.identity();
    };
    if (origin != buffers_.end() && usable(origin->second)) return invoking;
    for (auto& [handle, buffer] : buffers_) {
      if (usable(buffer) || (buffer.connection->catalog_only && buffer.identity == command.identity())) {
        buffer.close_after_titles = false;
        return buffer.target;
      }
    }

    auto connection = find_shared_connection(command.identity());
    const bool idle =
        connection && !connection->opening && !connection->transition &&
        std::ranges::none_of(buffers_, [&](const auto& item) { return item.second.connection == connection; });
    if (!idle) connection = make_connection(command, true);
    connection->catalog_only = true;
    const auto handle = next_handle();
    auto& buffer = buffers_.try_emplace(handle, handle, connection, std::move(cwd), std::string{}).first->second;
    if (idle) {
      buffer.session.use_initialized_catalog();
    } else {
      connection->opening = handle;
      start_transport(*connection);
      buffer.session.start_catalog(terminal_auth_);
    }
    publish(buffer);
    return buffer.target;
  });
}

void SessionManager::Impl::close_catalog(SessionTarget target, std::optional<rpc::Id> query, bool retain) {
  post([this, target, retain, query = std::move(query)] {
    const auto found = buffers_.find(target.handle);
    if (found == buffers_.end()) return;
    auto& buffer = found->second;
    if (buffer.target != target) return;
    if (query) buffer.session.cancel_catalog(*query);
    if (buffer.connection->catalog_only && !retain && buffer.session.has_pending_titles()) {
      buffer.close_after_titles = true;
    } else if (buffer.connection->catalog_only && !retain) {
      remove_buffer(target.handle);
    } else if (query && buffer.target == target) {
      command_applied(target.handle);
    }
  });
}

std::expected<void, std::string> SessionManager::Impl::begin_terminal_auth(SessionTarget target) {
  return execute(target, [this](Buffer& buffer) -> std::expected<void, std::string> {
    if (auto busy = busy_buffer(buffer)) return std::unexpected(std::move(*busy));
    if (!buffer.session.can_authenticate()) return std::unexpected("Wait until the agent is idle to sign in.");
    buffer.connection->transition = Transition{buffer.target.handle, TransitionKind::TerminalAuth};
    return {};
  });
}

std::expected<void, std::string> SessionManager::Impl::finish_terminal_auth(SessionTarget target, bool success) {
  return execute(
      target,
      [this, success](Buffer& buffer) -> std::expected<void, std::string> {
        const auto previous = buffer.connection;
        if (!previous->transition || previous->transition->kind != TransitionKind::TerminalAuth) {
          return std::unexpected("Terminal sign-in is no longer pending.");
        }
        previous->transition.reset();
        if (!success) return {};
        stop_transport(*previous);
        for (auto& [handle, other] : buffers_) {
          if (handle == buffer.target.handle || other.connection != previous) continue;
          other.session.disconnected(
              "The agent reconnected after terminal sign-in. Use M-x reopen-session to reconnect this buffer.");
          other.remote_id.clear();
          other.inbound_requests.clear();
          changed_.insert(handle);
        }
        retire_connection(*previous);
        auto connection = make_connection(previous->command, previous->catalog_only);
        buffer.connection = connection;
        buffer.target.generation = connection->generation;
        buffer.remote_id.clear();
        buffer.inbound_requests.clear();
        connection->opening = buffer.target.handle;
        start_transport(*connection);
        auto reopen = buffer.session.reconnect_after_terminal_authentication(&connection->protocol);
        if (reopen && reopen->empty()) buffer.reset_after_open = true;
        publish_changed();
        return {};
      },
      TransitionAccess::Owner);
}

std::expected<void, std::string> SessionManager::Impl::refresh_quota(SessionTarget target) {
  return execute(target, [this](Buffer& buffer) -> std::expected<void, std::string> {
    auto& connection = *buffer.connection;
    if (!connection.active) return std::unexpected("The agent is not connected.");
    const auto sent = connection.protocol.request_quota(buffer.target.handle);
    if (!sent) return std::unexpected(std::string(sent.error()));
    if (*sent) {
      connection_changed(connection);
      publish_changed();
    }
    return {};
  });
}

std::expected<void, std::string> SessionManager::Impl::logout(SessionTarget target) {
  return execute(target, [this](Buffer& buffer) -> std::expected<void, std::string> {
    if (auto busy = busy_buffer(buffer)) return std::unexpected(std::move(*busy));
    buffer.session.logout();
    if (buffer.session.state() == State::LoggingOut) {
      buffer.connection->transition = Transition{buffer.target.handle, TransitionKind::Logout};
    }
    return {};
  });
}

std::expected<void, std::string> SessionManager::Impl::choose_permission(SessionTarget target, std::uint64_t sequence,
                                                                         std::optional<std::size_t> option) {
  return execute(
      target,
      [=](Buffer& buffer) -> std::expected<void, std::string> {
        if (buffer.session.permission_sequence() != sequence)
          return std::unexpected("This permission request is no longer pending.");
        return buffer.session.choose_permission(option);
      },
      TransitionAccess::Owner);
}

std::expected<void, std::string> SessionManager::Impl::answer_elicitation(SessionTarget target, std::uint64_t sequence,
                                                                          acp::FormAction action,
                                                                          std::optional<acp::FormValues> values) {
  return execute(
      target,
      [sequence, action, values = std::move(values)](Buffer& buffer) mutable -> std::expected<void, std::string> {
        return buffer.session.answer_elicitation(sequence, action, std::move(values));
      },
      TransitionAccess::Owner);
}

}  // namespace mitten
