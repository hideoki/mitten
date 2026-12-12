// Routing of decoded agent frames to buffers by request owner, remote session ID and inbound request ID, and the
// route tables and title propagation that routing maintains.
#include <algorithm>
#include <utility>

#include "acp_wire.hpp"
#include "session_manager_impl.hpp"

namespace mitten {
namespace {

using State = acp::Session::State;
using Trace = EventTrace::Kind;

}  // namespace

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

void SessionManager::Impl::connection_changed(const Connection& connection) {
  for (const auto& [handle, buffer] : buffers_) {
    if (buffer.connection.get() == &connection) changed_.insert(handle);
  }
}

void SessionManager::Impl::route_response(Connection& connection, const acp::AgentConnection::PendingRpc& request,
                                          const rpc::Incoming& message) {
  if (request.method == "quota/status") {
    // Quota belongs to the connection. The buffer that asked may have closed since.
    connection.protocol.apply_quota_response(message);
    connection_changed(connection);
    return;
  }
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
  } else if (message.method == "quota/status_update") {
    if (connection.protocol.apply_quota_update(message.params.str)) connection_changed(connection);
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

}  // namespace mitten
