#include <algorithm>
#include <utility>

#include "session_manager_impl.hpp"

namespace mitten {
namespace {

using acp::Session;
using State = Session::State;

}  // namespace

acp::SessionInfo SessionManager::Impl::saved_info(const Session& session) {
  return {std::string(session.session_id()), std::string(session.cwd()), session.session_metadata().title,
          session.session_metadata().updated_at, session.additional_directories()};
}

void SessionManager::Impl::report_connection(Connection& connection, std::string text) {
  auto found = connection.opening ? buffers_.find(*connection.opening) : buffers_.end();
  if (found == buffers_.end()) {
    found =
        std::ranges::find_if(buffers_, [&](const auto& entry) { return entry.second.connection.get() == &connection; });
  }
  if (found == buffers_.end()) return;
  found->second.session.report("Agent connection " + std::to_string(connection.generation) + " · " + text);
  changed_.insert(found->first);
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

std::expected<void, std::string> SessionManager::cancel_creation(SessionTarget target) {
  return impl_->cancel_creation(target);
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

std::vector<SessionTitleChange> SessionManager::Impl::take_title_changes() {
  return publication_store_.take_title_changes();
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
