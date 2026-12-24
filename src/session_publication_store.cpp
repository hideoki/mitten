#include "session_publication_store.hpp"

#include <iterator>
#include <utility>

#include "event_trace.hpp"

namespace mitten {
namespace {

using Publication = SessionPublication;

Publication consume(Publication& publication) {
  auto result = std::exchange(publication, {});
  publication.snapshot = result.snapshot;
  return result;
}

}  // namespace

void SessionPublicationStore::subscribe(std::function<void()> wake) {
  std::lock_guard lock(mutex_);
  subscriber_ = std::move(wake);
  repaint_pending_ = false;
  notify_subscriber();
}

void SessionPublicationStore::publish(SessionHandle handle, Publication next, EventTrace& trace) {
  std::lock_guard lock(mutex_);
  auto& publication = publications_[handle];
  if (trace.enabled()) {
    const auto* previous = publication.snapshot.get();
    const auto generation = next.snapshot->target().generation;
    if (!previous || previous->state() != next.snapshot->state()) {
      trace.record(EventTrace::Kind::BufferState, handle, generation,
                   static_cast<std::uint64_t>(next.snapshot->state()));
    }
    if (next.reset_transcript || next.snapshot->changed_interaction_or_state(previous)) {
      trace.record(EventTrace::Kind::SnapshotPublished, handle, generation, next.snapshot->revision());
    }
  }
  publication.snapshot = std::move(next.snapshot);
  if (next.reset_transcript) {
    publication.events.clear();
    publication.reset_transcript = true;
  }
  publication.events.insert(publication.events.end(), std::make_move_iterator(next.events.begin()),
                            std::make_move_iterator(next.events.end()));
  if (next.catalog_reply) publication.catalog_reply = std::move(next.catalog_reply);
  if (next.deleted_session) publication.deleted_session = std::move(next.deleted_session);
  notify_subscriber();
}

void SessionPublicationStore::publish_title_change(SessionTitleChange change) {
  std::lock_guard lock(mutex_);
  title_changes_.push_back(std::move(change));
  notify_subscriber();
}

std::vector<SessionTitleChange> SessionPublicationStore::take_title_changes() {
  std::lock_guard lock(mutex_);
  return std::exchange(title_changes_, {});
}

void SessionPublicationStore::remove(SessionHandle handle) {
  std::lock_guard lock(mutex_);
  publications_.erase(handle);
  notify_subscriber();
}

Publication SessionPublicationStore::read(SessionHandle handle) {
  std::lock_guard lock(mutex_);
  repaint_pending_ = false;
  const auto entry = publications_.find(handle);
  return entry == publications_.end() ? Publication{} : consume(entry->second);
}

std::map<SessionHandle, Publication> SessionPublicationStore::read_all() {
  std::lock_guard lock(mutex_);
  repaint_pending_ = false;
  std::map<SessionHandle, Publication> result;
  for (auto& [handle, publication] : publications_) result.emplace(handle, consume(publication));
  return result;
}

std::shared_ptr<const SessionSnapshot> SessionPublicationStore::snapshot(SessionHandle handle) const {
  std::lock_guard lock(mutex_);
  const auto entry = publications_.find(handle);
  return entry == publications_.end() ? nullptr : entry->second.snapshot;
}

bool SessionPublicationStore::try_claim_debug_request() { return !debug_request_pending_.exchange(true); }

void SessionPublicationStore::publish_debug(SessionDebugSnapshot snapshot) {
  std::lock_guard lock(mutex_);
  debug_snapshot_ = std::move(snapshot);
  debug_request_pending_ = false;
  notify_subscriber();
}

std::optional<SessionDebugSnapshot> SessionPublicationStore::take_debug_snapshot() {
  const std::unique_lock lock(mutex_, std::try_to_lock);
  if (!lock) return {};
  return std::exchange(debug_snapshot_, {});
}

void SessionPublicationStore::notify_subscriber() {
  if (!subscriber_ || repaint_pending_) return;
  repaint_pending_ = true;
  subscriber_();
}

}  // namespace mitten
