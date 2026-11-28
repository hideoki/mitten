#pragma once

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>

#include "session_manager.hpp"

namespace mitten {

class SessionPublicationStore {
public:
  void subscribe(std::function<void()> wake);
  void publish(SessionHandle handle, SessionManager::Publication next, EventTrace& trace);
  void remove(SessionHandle handle);
  SessionManager::Publication read(SessionHandle handle);
  std::map<SessionHandle, SessionManager::Publication> read_all();
  std::shared_ptr<const SessionSnapshot> snapshot(SessionHandle handle) const;

  bool try_claim_debug_request();
  void publish_debug(SessionManager::DebugSnapshot snapshot);
  std::optional<SessionManager::DebugSnapshot> take_debug_snapshot();

private:
  // Hold the lock through notification so unsubscription waits for an in-flight callback.
  void notify_subscriber();

  mutable std::mutex mutex_;
  std::map<SessionHandle, SessionManager::Publication> publications_;
  std::function<void()> subscriber_;
  bool repaint_pending_ = false;
  std::optional<SessionManager::DebugSnapshot> debug_snapshot_;
  std::atomic_bool debug_request_pending_ = false;
};

}  // namespace mitten
