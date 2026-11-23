#include "session_manager.hpp"

#include <atomic>
#include <iterator>
#include <utility>

#include "acp_v1_wire.hpp"

namespace mitten {

ConnectionGeneration SessionManager::next_generation() {
  static std::atomic<ConnectionGeneration> sequence{0};
  return ++sequence;
}

SessionHandle SessionManager::next_handle() {
  static std::atomic<SessionHandle> sequence{0};
  return ++sequence;
}

namespace {

using acp_v1::Session;
using State = Session::State;

template <class T>
std::optional<T> copy_question(const T* question) {
  if (!question) return {};
  return *question;
}

}  // namespace

SessionSnapshot::SessionSnapshot(std::string cwd) : status_("No open session"), cwd_(std::move(cwd)) {}

SessionSnapshot::SessionSnapshot(SessionTarget target, std::uint64_t revision, const Session& session)
    : target_(target),
      revision_(revision),
      state_(session.state()),
      status_(session.status()),
      cwd_(session.cwd()),
      agent_(session.agent()),
      session_id_(session.session_id()),
      protocol_version_(session.protocol_version()),
      catalog_pending_(session.catalog_pending()),
      can_submit_(session.can_submit()),
      can_cancel_(session.can_cancel()),
      can_delete_sessions_(session.can_delete_sessions()),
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
      form_(copy_question(session.form())),
      url_elicitation_(copy_question(session.url_elicitation())),
      permission_sequence_(session.permission_sequence()),
      elicitation_sequence_(session.elicitation_sequence()) {
  if (protocol_version_ == 2 && can_submit_) {
    for (const auto& id : session.transcript().tools()) {
      if (session.can_cancel_activity(id)) cancellable_activities_.insert(id);
    }
  }
  unanswered_prompts_.reserve(session.unanswered_prompts().size());
  for (const auto& prompt : session.unanswered_prompts()) {
    unanswered_prompts_.push_back({prompt.number, prompt.session_id, prompt.text});
  }
}

SessionManager::Buffer::Buffer(SessionTarget target, acp_v1::AgentConnection& connection, std::string cwd,
                               std::string resume_id, const AgentCommand& command)
    : target(target),
      session(connection, std::move(cwd), std::move(resume_id), command.session, {}, target.handle),
      identity(SessionManager::identity(command)) {}

SessionManager::SessionManager(AgentCommand command, std::string cwd, std::string resume_id,
                               std::string protocol_log_path, bool prefer_v2)
    : command_(std::move(command)),
      protocol_log_path_(std::move(protocol_log_path)),
      prefer_v2_(prefer_v2),
      primary_handle_(next_handle()),
      generation_(next_generation()),
      connection_(prefer_v2_) {
  buffers_.try_emplace(primary_handle_, SessionTarget{primary_handle_, generation_}, connection_, std::move(cwd),
                       std::move(resume_id), command_);
  publish(primary());
  executor_ = std::thread([this] { run(); });
}

SessionManager::~SessionManager() { shutdown(); }

void SessionManager::start(bool terminal_auth) {
  post([this, terminal_auth] {
    if (connected_) return;
    terminal_auth_ = terminal_auth;
    start_transport();
    opening_ = primary_handle_;
    primary().session.start(terminal_auth);
    publish(primary());
  });
}

void SessionManager::shutdown() {
  subscribe({});
  {
    std::lock_guard lock(queue_mutex_);
    stopping_ = true;
  }
  work_.notify_one();
  if (executor_.joinable()) executor_.join();
}

bool SessionManager::post(std::function<void()> operation) {
  {
    std::lock_guard lock(queue_mutex_);
    if (stopping_) return false;
    queue_.push_back(std::move(operation));
  }
  work_.notify_one();
  return true;
}

void SessionManager::wake_transport() {
  {
    std::lock_guard lock(queue_mutex_);
    transport_pending_ = true;
  }
  work_.notify_one();
}

void SessionManager::start_transport() {
  connection_.replace_transport(command_, [this] { wake_transport(); }, protocol_log_path_);
  connected_ = true;
}

void SessionManager::stop_transport() {
  connected_ = false;
  auto batch = connection_.stop_transport();
  apply_batch(batch);
}

bool SessionManager::drain() {
  constexpr std::size_t BATCH_LIMIT = 64;
  auto batch = connection_.drain(BATCH_LIMIT);
  apply_batch(batch);
  return batch.more;
}

void SessionManager::apply_batch(StdioTransport::Batch& batch) {
  for (const auto& message : batch.messages) {
    route(message);
    if (connection_.needs_v1_fallback() && connected_) {
      connection_.stop_transport();
      generation_ = next_generation();
      auto& buffer = buffers_.at(*opening_);
      buffer.target.generation = generation_;
      start_transport();
      buffer.session.start_v1_fallback();
      changed_.insert(buffer.target.handle);
      batch.more = false;
      batch.disconnect_reason.clear();
      break;
    }
  }
  if (!batch.disconnect_reason.empty()) disconnect(std::move(batch.disconnect_reason));
  publish_changed();
}

void SessionManager::disconnect(std::string reason) {
  connected_ = false;
  opening_.reset();
  pending_opens_.clear();
  remote_routes_.clear();
  inbound_routes_.clear();
  detached_ids_.clear();
  if (transition_ && transition_->kind == TransitionKind::Logout) transition_.reset();
  for (auto& [handle, buffer] : buffers_) {
    if (buffer.target.generation != generation_) continue;
    if (buffer.session.state() != State::Failed) buffer.session.disconnected(reason);
    buffer.close_requested = false;
    buffer.reopening_detached_id.reset();
    buffer.inbound_requests.clear();
    buffer.remote_id.clear();
    changed_.insert(handle);
  }
}

void SessionManager::route(std::string_view line) {
  auto frame = connection_.decode(line);
  if (frame.fatal) {
    disconnect(std::move(frame.diagnostic));
    return;
  }
  if (!frame.diagnostic.empty()) {
    report_connection(std::move(frame.diagnostic));
  }
  if (!frame.message) return;
  const auto& message = *frame.message;
  if (frame.request) {
    route_response(*frame.request, message);
  } else if (message.id) {
    route_request(message);
  } else if (message.method == "session/update") {
    route_update(message);
  } else {
    route_notification(message);
  }
}

SessionManager::Buffer* SessionManager::find_remote(std::string_view id) {
  const auto entry = remote_routes_.find(id);
  return entry == remote_routes_.end() ? nullptr : &buffers_.at(entry->second);
}

void SessionManager::route_response(const acp_v1::AgentConnection::PendingRpc& request, const rpc::Incoming& message) {
  const auto found = buffers_.find(request.owner);
  if (found == buffers_.end()) {
    if (opening_ == request.owner) {
      opening_.reset();
      start_next_open();
    }
    return;
  }
  auto& buffer = found->second;
  auto& session = buffer.session;
  if (!message.error && request.method == "session/new" && session.opening()) {
    const auto result = rpc::read<acp_v1::wire::SessionId>(message.result.str);
    if (result && find_remote(result->session_id)) {
      session.reject_open("The agent returned an already attached session ID.");
    }
  }
  session.apply(message);
  if (buffer.close_requested && request.method == "session/close") {
    buffer.close_requested = false;
    if (session.state() == State::Closed) {
      remove_buffer(request.owner);
      return;
    }
  }
  if (request.method == "logout" && transition_ && transition_->owner == request.owner) transition_.reset();
  if (buffer.reopening_detached_id && !session.opening() && session.state() != State::AuthenticationRequired) {
    if (session.attached_id().empty()) detached_ids_.insert(*buffer.reopening_detached_id);
    buffer.reopening_detached_id.reset();
  }
  update_routes(buffer);
  changed_.insert(request.owner);
  if (opening_ == request.owner && !session.opening() && session.state() != State::Authenticating &&
      session.state() != State::AuthenticationRequired && !connection_.needs_v1_fallback()) {
    opening_.reset();
    start_next_open();
  }
}

void SessionManager::route_update(const rpc::Incoming& message) {
  auto update = rpc::read<acp_v1::SessionUpdate>(message.params.str);
  if (!update || update->session_id.empty() || update->update.str.empty()) {
    if (!connection_.use_v2()) {
      report_connection("Invalid session/update notification");
    }
    return;
  }
  if (detached_ids_.contains(update->session_id)) return;
  if (auto* buffer = find_remote(update->session_id)) {
    buffer->session.apply_update(*update);
    changed_.insert(buffer->target.handle);
    return;
  }
  for (auto& [handle, buffer] : buffers_) {
    if (buffer.target.generation == generation_ && !buffer.remote_id.empty() &&
        buffer.session.owns_subagent(update->session_id)) {
      buffer.session.apply_update(*update);
      changed_.insert(handle);
      return;
    }
  }
  if (!opening_) return;
  const auto candidate = buffers_.find(*opening_);
  if (candidate != buffers_.end() && candidate->second.session.opening() &&
      !candidate->second.session.stage_open_update(std::move(*update))) {
    update_routes(candidate->second);
    changed_.insert(candidate->first);
  }
}

void SessionManager::route_request(const rpc::Incoming& message) {
  const auto& id = *message.id;
  if (inbound_routes_.contains(id)) return;
  const auto address = rpc::read<acp_v1::wire::RequestAddress>(message.params.str);
  Buffer* buffer = nullptr;
  if (address && address->session_id) {
    buffer = find_remote(*address->session_id);
    if (!buffer && opening_) {
      const auto candidate = buffers_.find(*opening_);
      if (candidate != buffers_.end() && !address->session_id->empty() &&
          candidate->second.session.opening_id() == *address->session_id) {
        buffer = &candidate->second;
      }
    }
  } else if (address && address->request_id && message.method == "elicitation/create") {
    if (const auto* parent = connection_.pending(*address->request_id)) {
      const auto found = buffers_.find(parent->owner);
      if (found != buffers_.end()) buffer = &found->second;
    }
  }
  if (!buffer) {
    const bool recognized = message.method == "session/request_permission" || message.method == "elicitation/create";
    const bool detached = address && address->session_id && detached_ids_.contains(*address->session_id);
    const auto error = detached && recognized ? rpc::Error{-32800, "The session is detached"}
                       : recognized           ? rpc::Error{-32602, "Invalid session or request scope"}
                                              : rpc::Error{-32601, "Method not supported"};
    if (!connection_.send(rpc::ErrorResponse{.id = id, .error = error})) {
      disconnect("Could not send a JSON-RPC message to the agent");
    }
    return;
  }
  buffer->session.apply(message);
  update_routes(*buffer);
  changed_.insert(buffer->target.handle);
}

void SessionManager::route_notification(const rpc::Incoming& message) {
  if (message.method == "$/cancel_request") {
    const auto address = rpc::read<acp_v1::wire::RequestAddress>(message.params.str);
    if (!address || !address->request_id) return;
    const auto owner = inbound_routes_.find(*address->request_id);
    if (owner == inbound_routes_.end()) return;
    auto& buffer = buffers_.at(owner->second);
    buffer.session.apply(message);
    update_routes(buffer);
    changed_.insert(buffer.target.handle);
  } else if (message.method == "elicitation/complete") {
    const auto complete = rpc::read<acp_v1::wire::ElicitationComplete>(message.params.str);
    if (!complete) return;
    for (auto& [handle, buffer] : buffers_) {
      if (buffer.session.has_url_elicitation(complete->elicitation_id)) {
        buffer.session.apply(message);
        changed_.insert(handle);
        return;
      }
    }
  }
}

void SessionManager::update_routes(Buffer& buffer) {
  const auto handle = buffer.target.handle;
  const auto id = buffer.session.attached_id();
  if (id != buffer.remote_id) {
    if (!buffer.remote_id.empty()) remote_routes_.erase(buffer.remote_id);
    buffer.remote_id = id;
    if (!id.empty() && connected_) remote_routes_.try_emplace(buffer.remote_id, handle);
  }
  auto inbound = buffer.session.inbound_requests();
  if (inbound != buffer.inbound_requests) {
    for (const auto& request_id : buffer.inbound_requests) inbound_routes_.erase(request_id);
    for (const auto& request_id : inbound) inbound_routes_.try_emplace(request_id, handle);
    buffer.inbound_requests = std::move(inbound);
  }
}

void SessionManager::command_applied(SessionHandle handle) {
  const auto found = buffers_.find(handle);
  if (found == buffers_.end()) return;
  auto& buffer = found->second;
  if (!opening_ && buffer.session.opening()) opening_ = handle;
  update_routes(buffer);
  publish(buffer);
}

void SessionManager::publish_changed() {
  for (const auto handle : std::exchange(changed_, {})) {
    if (auto buffer = buffers_.find(handle); buffer != buffers_.end()) publish(buffer->second);
  }
}

std::expected<SessionHandle, std::string> SessionManager::open(SessionTarget invoking, std::string cwd,
                                                               std::optional<acp_v1::SessionInfo> saved) {
  if (!invoking.handle) {
    auto reply = dispatch([this, cwd = std::move(cwd), saved = std::move(saved)]() mutable {
      return reserve_open(std::move(cwd), std::move(saved));
    });
    if (!reply) return std::unexpected(std::move(reply.error()));
    return std::move(*reply);
  }
  auto reply = execute(invoking, [this, cwd = std::move(cwd), saved = std::move(saved)](Buffer&) mutable {
    return reserve_open(std::move(cwd), std::move(saved));
  });
  if (!reply) return std::unexpected(std::move(reply.error()));
  return std::move(*reply);
}

std::expected<SessionHandle, std::string> SessionManager::reserve_open(std::string cwd,
                                                                       std::optional<acp_v1::SessionInfo> saved) {
  if (transition_) return std::unexpected("The agent connection is changing.");
  if (saved && saved->session_id.empty()) return std::unexpected("A saved session ID is required.");
  if (saved) {
    if (const auto* attached = find_remote(saved->session_id)) return attached->target.handle;
    if (opening_) {
      const auto candidate = buffers_.find(*opening_);
      if (candidate != buffers_.end() && candidate->second.session.opening_id() == saved->session_id) {
        return candidate->first;
      }
    }
    for (const auto& queued : pending_opens_) {
      if (queued.saved && queued.saved->session_id == saved->session_id) return queued.handle;
    }
  }
  const auto handle = next_handle();
  auto [entry, inserted] = buffers_.try_emplace(handle, SessionTarget{handle, generation_}, connection_, std::move(cwd),
                                                std::string{}, command_);
  if (!connected_) {
    stop_transport();
    connection_.select_protocol(prefer_v2_);
    auto& buffer = entry->second;
    reset_connection(buffer);
    if (saved) buffer.session.prepare_reopen(connection_, *saved, command_.session);
    buffer.session.start(terminal_auth_);
    publish(buffer);
  } else {
    pending_opens_.push_back({handle, std::move(saved)});
    publish(entry->second);
    start_next_open();
  }
  return handle;
}

void SessionManager::start_next_open() {
  while (connected_ && !opening_ && !pending_opens_.empty()) {
    auto open = std::move(pending_opens_.front());
    pending_opens_.pop_front();
    auto& buffer = buffers_.at(open.handle);
    if (open.saved && detached_ids_.erase(open.saved->session_id))
      buffer.reopening_detached_id = open.saved->session_id;
    if (open.retaining_buffer) buffer.session.prepare_reopen(connection_, *open.saved, command_.session);
    buffer.session.begin_open(std::move(open.saved));
    if (buffer.session.opening()) {
      opening_ = open.handle;
    } else if (buffer.reopening_detached_id) {
      detached_ids_.insert(*buffer.reopening_detached_id);
      buffer.reopening_detached_id.reset();
    }
    publish(buffer);
  }
}

void SessionManager::run() {
  bool more = false;
  for (;;) {
    std::function<void()> operation;
    bool transport_ready;
    {
      std::unique_lock lock(queue_mutex_);
      work_.wait(lock, [&] { return stopping_ || more || transport_pending_ || !queue_.empty(); });
      if (queue_.empty() && stopping_) break;
      transport_ready = std::exchange(transport_pending_, false) || more;
      if (!queue_.empty()) {
        operation = std::move(queue_.front());
        queue_.pop_front();
      }
    }
    more = transport_ready && drain();
    if (operation) operation();
  }
  stop_transport();
}

void SessionManager::publish(Buffer& buffer) {
  Publication next{.snapshot = std::make_shared<SessionSnapshot>(buffer.target, ++revision_, buffer.session),
                   .events = buffer.session.take_events(),
                   .reset_transcript = std::exchange(buffer.transcript_epoch, buffer.session.transcript_epoch()) !=
                                       buffer.session.transcript_epoch(),
                   .session_page = buffer.session.take_session_page(),
                   .recent_sessions = buffer.session.take_recent_sessions(),
                   .deleted_session = buffer.session.take_deleted_session()};
  if (buffer.reset_after_open && !buffer.session.session_id().empty()) {
    next.reset_transcript |= *buffer.reset_after_open || buffer.session.replays_session_history();
    buffer.reset_after_open.reset();
  }
  std::lock_guard lock(publication_mutex_);
  auto& publication = publications_[buffer.target.handle];
  publication.snapshot = std::move(next.snapshot);
  if (next.reset_transcript) {
    publication.events.clear();
    publication.reset_transcript = true;
  }
  publication.events.insert(publication.events.end(), std::make_move_iterator(next.events.begin()),
                            std::make_move_iterator(next.events.end()));
  if (next.session_page) publication.session_page = std::move(next.session_page);
  if (next.recent_sessions) publication.recent_sessions = std::move(next.recent_sessions);
  if (next.deleted_session) publication.deleted_session = std::move(next.deleted_session);
  notify_subscriber();
}

void SessionManager::subscribe(std::function<void()> wake) {
  std::lock_guard lock(publication_mutex_);
  subscriber_ = std::move(wake);
  repaint_pending_ = false;
  notify_subscriber();
}

void SessionManager::notify_subscriber() {
  if (!subscriber_ || repaint_pending_) return;
  repaint_pending_ = true;
  subscriber_();
}

SessionManager::Publication SessionManager::read(SessionHandle handle) {
  std::lock_guard lock(publication_mutex_);
  repaint_pending_ = false;
  const auto entry = publications_.find(handle ? handle : primary_handle_);
  if (entry == publications_.end()) return {};
  auto published = std::exchange(entry->second, {});
  entry->second.snapshot = published.snapshot;
  return published;
}

std::map<SessionHandle, SessionManager::Publication> SessionManager::read_all() {
  std::lock_guard lock(publication_mutex_);
  repaint_pending_ = false;
  std::map<SessionHandle, Publication> result;
  for (auto& [handle, publication] : publications_) {
    auto read = std::exchange(publication, {});
    publication.snapshot = read.snapshot;
    result.emplace(handle, std::move(read));
  }
  return result;
}

std::shared_ptr<const SessionSnapshot> SessionManager::snapshot(SessionHandle handle) const {
  std::lock_guard lock(publication_mutex_);
  const auto entry = publications_.find(handle ? handle : primary_handle_);
  return entry == publications_.end() ? nullptr : entry->second.snapshot;
}

}  // namespace mitten
