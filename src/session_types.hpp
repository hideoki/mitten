#pragma once

#include <chrono>
#include <compare>
#include <cstdint>
#include <optional>

namespace mitten {

using SessionHandle = std::uint64_t;
// Owns requests that belong to a connection rather than a buffer. Buffer handles start at 1, so removing a buffer
// never cancels them.
inline constexpr SessionHandle CONNECTION_OWNER = 0;
using ConnectionGeneration = std::uint64_t;

struct SessionTarget {
  SessionHandle handle = 0;
  ConnectionGeneration generation = 0;

  auto operator<=>(const SessionTarget&) const = default;
};

struct AgentDeadlines {
  std::chrono::milliseconds control{30'000};
  std::chrono::milliseconds session_setup{120'000};
  std::chrono::milliseconds cancellation{10'000};
};

namespace acp {

enum class SessionState {
  Starting,
  ReviewingRoots,
  LoadingOptions,
  ReviewingOptions,
  CreatingSession,
  LoadingSession,
  ClosingSession,
  DeletingSession,
  Closed,
  SettingConfig,
  AuthenticationRequired,
  Authenticating,
  LoggingOut,
  Ready,
  Running,
  Cancelling,
  Failed
};

struct TurnTiming {
  std::chrono::steady_clock::time_point started_at;
  std::optional<std::chrono::steady_clock::time_point> finished_at;
};

}  // namespace acp
}  // namespace mitten
