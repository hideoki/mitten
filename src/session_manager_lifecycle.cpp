#include <algorithm>
#include <utility>

#include "session_manager.hpp"

namespace mitten {
namespace {

using acp_v1::Session;
using State = Session::State;

}  // namespace

SessionManager::AgentIdentity SessionManager::identity(const AgentCommand& command) {
  if (command.preset_name) return *command.preset_name;
  return command.argv;
}

acp_v1::SessionInfo SessionManager::saved_info(const Session& session) {
  return {std::string(session.session_id()), std::string(session.cwd()), session.session_metadata().title,
          session.session_metadata().updated_at};
}

void SessionManager::report_connection(std::string text) {
  if (buffers_.empty()) return;
  const auto owner = opening_.value_or(primary_handle_);
  auto found = buffers_.find(owner);
  if (found == buffers_.end()) found = buffers_.begin();
  found->second.session.report(std::move(text));
  changed_.insert(found->first);
}

std::optional<std::string> SessionManager::busy_buffer(SessionHandle invoking) const {
  if (!connected_) return {};
  for (const auto& [handle, buffer] : buffers_) {
    if (buffer.target.generation != generation_) continue;
    const auto& session = buffer.session;
    if (session.has_pending_work() || (opening_ == handle && handle != invoking)) {
      const auto name = session.session_id().empty() ? session.cwd() : session.session_id();
      return "Session '" + std::string(name) + "' has active work or a pending interaction.";
    }
  }
  return {};
}

void SessionManager::remove_buffer(SessionHandle handle) {
  const auto found = buffers_.find(handle);
  auto& buffer = found->second;
  if (!buffer.remote_id.empty()) {
    if (buffer.target.generation == generation_ && connected_) detached_ids_.insert(buffer.remote_id);
    remote_routes_.erase(buffer.remote_id);
  }
  for (const auto& request : buffer.inbound_requests) inbound_routes_.erase(request);
  if (opening_ != handle) connection_.clear_pending(handle);
  buffers_.erase(found);
  {
    std::lock_guard lock(publication_mutex_);
    publications_.erase(handle);
    notify_subscriber();
  }
}

std::expected<void, std::string> SessionManager::close(SessionTarget target) {
  auto reply = execute(target, [this](Buffer& buffer) -> std::expected<void, std::string> {
    if (buffer.session.has_pending_work()) return std::unexpected("Wait until this session is idle to close it.");
    if (!buffer.remote_id.empty() && connected_ && buffer.session.can_close_remotely() &&
        buffer.session.state() == State::Ready) {
      if (!buffer.session.close_session()) return std::unexpected("Could not close the session.");
      buffer.close_requested = true;
    } else {
      remove_buffer(buffer.target.handle);
    }
    return {};
  });
  if (!reply) return std::unexpected(std::move(reply.error()));
  return std::move(*reply);
}

std::expected<bool, std::string> SessionManager::delete_history(SessionTarget target, std::string id) {
  auto reply = execute(target, [this, id = std::move(id)](Buffer& buffer) -> std::expected<bool, std::string> {
    for (const auto& [handle, candidate] : buffers_) {
      if (candidate.identity == buffer.identity &&
          (candidate.session.session_id() == id || candidate.session.opening_id() == id)) {
        return std::unexpected("Close this open buffer before deleting its saved history.");
      }
    }
    for (const auto& candidate : pending_opens_) {
      if (candidate.saved && candidate.saved->session_id == id) {
        return std::unexpected("Wait for the pending open to finish before deleting its saved history.");
      }
    }
    return buffer.session.delete_session(id);
  });
  if (!reply) return std::unexpected(std::move(reply.error()));
  return std::move(*reply);
}

void SessionManager::reset_connection(Buffer& buffer) {
  generation_ = next_generation();
  buffer.target.generation = generation_;
  opening_ = buffer.target.handle;
  start_transport();
}

std::expected<SessionHandle, std::string> SessionManager::restart(SessionTarget target, AgentCommand command,
                                                                  std::string resume_id, bool terminal_auth) {
  auto reply = execute(target,
                       [this, command = std::move(command), resume_id = std::move(resume_id),
                        terminal_auth](Buffer& buffer) mutable -> std::expected<SessionHandle, std::string> {
                         if (command.argv.empty() || command.argv.front().empty())
                           return std::unexpected("The agent command is empty.");
                         if (auto busy = busy_buffer(buffer.target.handle)) return std::unexpected(std::move(*busy));
                         if (!resume_id.empty()) {
                           if (identity(command) != buffer.identity) {
                             return std::unexpected("Start a new session to use a different agent identity.");
                           }
                           if (buffer.session.state() == State::Ready && !buffer.session.can_reopen_sessions()) {
                             return std::unexpected(
                                 "This agent does not support reopening sessions. Use M-x restart-agent new to start a "
                                 "new conversation.");
                           }
                         }
                         auto saved = saved_info(buffer.session);
                         saved.session_id = std::move(resume_id);
                         stop_transport();
                         disconnect("The agent connection restarted. Use M-x reopen-session to reconnect this buffer.");
                         command_ = std::move(command);
                         connection_.select_protocol(prefer_v2_);
                         if (saved.session_id.empty()) {
                           const auto handle = next_handle();
                           auto [entry, inserted] =
                               buffers_.try_emplace(handle, SessionTarget{handle, generation_}, connection_, saved.cwd,
                                                    std::string{}, command_);
                           auto& fresh = entry->second;
                           reset_connection(fresh);
                           fresh.session.start(terminal_auth);
                           changed_.insert(handle);
                           publish_changed();
                           return handle;
                         }
                         reset_connection(buffer);
                         buffer.session.prepare_reopen(connection_, saved, command_.session);
                         buffer.session.start(terminal_auth);
                         publish_changed();
                         return buffer.target.handle;
                       });
  if (!reply) return std::unexpected(std::move(reply.error()));
  return std::move(*reply);
}

std::expected<void, std::string> SessionManager::reopen(SessionTarget target, bool terminal_auth) {
  auto reply = execute(target, [this, terminal_auth](Buffer& buffer) -> std::expected<void, std::string> {
    if (buffer.session.state() != State::Failed || buffer.session.session_id().empty()) {
      return std::unexpected("This buffer has no disconnected saved session to reopen.");
    }
    if (buffer.identity != identity(command_)) return std::unexpected("Reopen with the original agent preset.");
    if (opening_ == buffer.target.handle ||
        std::ranges::any_of(pending_opens_, [&](const Open& open) { return open.handle == buffer.target.handle; }))
      return std::unexpected("This buffer is already reopening.");
    auto saved = saved_info(buffer.session);
    if (connected_) {
      if (auto* attached = find_remote(saved.session_id); attached && attached != &buffer) {
        return std::unexpected("This saved session is already open in another buffer.");
      }
      buffer.target.generation = generation_;
      pending_opens_.push_back({buffer.target.handle, std::move(saved), true});
      start_next_open();
    } else {
      stop_transport();
      connection_.select_protocol(prefer_v2_);
      reset_connection(buffer);
      buffer.session.prepare_reopen(connection_, saved, command_.session);
      buffer.session.start(terminal_auth);
    }
    return {};
  });
  if (!reply) return std::unexpected(std::move(reply.error()));
  return std::move(*reply);
}

std::expected<void, std::string> SessionManager::begin_terminal_auth(SessionTarget target) {
  auto reply = execute(target, [this](Buffer& buffer) -> std::expected<void, std::string> {
    if (auto busy = busy_buffer(buffer.target.handle)) return std::unexpected(std::move(*busy));
    if (!buffer.session.can_authenticate()) return std::unexpected("Wait until the agent is idle to sign in.");
    transition_ = Transition{buffer.target.handle, TransitionKind::TerminalAuth};
    return {};
  });
  if (!reply) return std::unexpected(std::move(reply.error()));
  return std::move(*reply);
}

std::expected<std::optional<std::string>, std::string> SessionManager::finish_terminal_auth(SessionTarget target,
                                                                                            bool success) {
  auto reply = execute(
      target,
      [this, success](Buffer& buffer) -> std::expected<std::optional<std::string>, std::string> {
        if (!transition_ || transition_->kind != TransitionKind::TerminalAuth) {
          return std::unexpected("Terminal sign-in is no longer pending.");
        }
        transition_.reset();
        if (!success) return std::nullopt;
        stop_transport();
        // The invoking session owns the authentication retry and its pending open target.
        for (auto& [handle, other] : buffers_) {
          if (handle == buffer.target.handle || other.target.generation != generation_) continue;
          other.session.disconnected(
              "The agent reconnected after terminal sign-in. Use M-x reopen-session to reconnect this buffer.");
          other.remote_id.clear();
          other.inbound_requests.clear();
          changed_.insert(handle);
        }
        remote_routes_.clear();
        inbound_routes_.clear();
        detached_ids_.clear();
        pending_opens_.clear();
        buffer.remote_id.clear();
        buffer.inbound_requests.clear();
        reset_connection(buffer);
        auto reopen = buffer.session.reconnect_after_terminal_authentication();
        if (reopen && reopen->empty()) buffer.reset_after_open = true;
        publish_changed();
        return reopen;
      },
      true);
  if (!reply) return std::unexpected(std::move(reply.error()));
  return std::move(*reply);
}

std::expected<void, std::string> SessionManager::logout(SessionTarget target) {
  auto reply = execute(target, [this](Buffer& buffer) -> std::expected<void, std::string> {
    if (auto busy = busy_buffer(buffer.target.handle)) return std::unexpected(std::move(*busy));
    buffer.session.logout();
    if (buffer.session.state() == State::LoggingOut)
      transition_ = Transition{buffer.target.handle, TransitionKind::Logout};
    return {};
  });
  if (!reply) return std::unexpected(std::move(reply.error()));
  return std::move(*reply);
}

std::expected<void, std::string> SessionManager::choose_permission(SessionTarget target, std::uint64_t sequence,
                                                                   std::size_t option) {
  auto reply = execute(
      target,
      [=](Buffer& buffer) -> std::expected<void, std::string> {
        if (buffer.session.permission_sequence() != sequence)
          return std::unexpected("This permission request is no longer pending.");
        buffer.session.choose_permission(option);
        return {};
      },
      true);
  if (!reply) return std::unexpected(std::move(reply.error()));
  return std::move(*reply);
}

std::expected<void, std::string> SessionManager::answer_elicitation(SessionTarget target, std::uint64_t sequence,
                                                                    acp_v1::FormAction action,
                                                                    std::optional<acp_v1::FormValues> values) {
  auto reply = execute(
      target,
      [sequence, action, values = std::move(values)](Buffer& buffer) mutable -> std::expected<void, std::string> {
        if (buffer.session.elicitation_sequence() != sequence)
          return std::unexpected("This question is no longer pending.");
        if (values) return buffer.session.answer_form(action, std::move(*values));
        return buffer.session.answer_url(action);
      },
      true);
  if (!reply) return std::unexpected(std::move(reply.error()));
  return std::move(*reply);
}

}  // namespace mitten
