// Snapshot construction, publication to the store, title-change hand-off, and diagnostic snapshots.
#include <filesystem>
#include <utility>

#include "session_manager_impl.hpp"

namespace mitten {
namespace {

using acp::Session;
using State = Session::State;

template <class T>
std::optional<T> copy_question(const T* question) {
  if (!question) return {};
  return *question;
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
      can_set_config_(!agent_stopped && session.can_set_config()),
      has_pending_config_(session.has_pending_config()),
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
      quota_(session.quota()),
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

void SessionManager::Impl::publish_changed() {
  for (const auto handle : std::exchange(changed_, {})) {
    if (auto buffer = buffers_.find(handle); buffer != buffers_.end()) publish(buffer->second);
  }
}

void SessionManager::Impl::publish(Buffer& buffer) {
  // A send failure can settle title requests outside response routing.
  share_title_changes(buffer);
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

std::vector<SessionTitleChange> SessionManager::Impl::take_title_changes() {
  return publication_store_.take_title_changes();
}

}  // namespace mitten
