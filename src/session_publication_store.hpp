#pragma once

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include "session_publication.hpp"

namespace mitten {

class EventTrace;

class SessionPublicationStore {
public:
  void subscribe(std::function<void()> wake);
  void publish(SessionHandle handle, SessionPublication next, EventTrace& trace);
  void remove(SessionHandle handle);
  void publish_title_change(SessionTitleChange change);
  std::vector<SessionTitleChange> take_title_changes();
  SessionPublication read(SessionHandle handle);
  std::map<SessionHandle, SessionPublication> read_all();
  std::shared_ptr<const SessionSnapshot> snapshot(SessionHandle handle) const;

  bool try_claim_debug_request();
  void publish_debug(SessionDebugSnapshot snapshot);
  std::optional<SessionDebugSnapshot> take_debug_snapshot();

private:
  // Hold the lock through notification so unsubscription waits for an in-flight callback.
  void notify_subscriber();

  mutable std::mutex mutex_;
  std::map<SessionHandle, SessionPublication> publications_;
  std::function<void()> subscriber_;
  bool repaint_pending_ = false;
  std::optional<SessionDebugSnapshot> debug_snapshot_;
  std::vector<SessionTitleChange> title_changes_;
  std::atomic_bool debug_request_pending_ = false;
};

}  // namespace mitten
