#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace mitten {

std::string_view diagnostic_rpc_method(std::string_view method);

class EventTrace {
public:
  static constexpr std::size_t CAPACITY = 512;

  enum class Kind {
    ConnectionStarted,
    ConnectionEnded,
    AgentStopped,
    AgentContinued,
    RpcSent,
    RpcSendFailed,
    RpcResponse,
    RpcError,
    RpcTimeout,
    AgentRequest,
    TurnCancelRequested,
    CancelTimeout,
    Dispatch,
    BufferState,
    SnapshotPublished,
    SnapshotApplied,
    BufferSelected,
  };

  struct Entry {
    std::uint64_t sequence;
    std::chrono::microseconds elapsed;
    Kind kind;
    std::uint64_t buffer;
    std::uint64_t generation;
    std::uint64_t value;
    std::string_view method;
  };

  struct Snapshot {
    std::vector<Entry> entries;
    std::uint64_t overwritten = 0;
    std::uint64_t dropped = 0;
    bool enabled = false;
  };

  void set_enabled(bool enabled);
  bool enabled() const { return enabled_.load(std::memory_order_relaxed); }
  void record(Kind kind, std::uint64_t buffer = 0, std::uint64_t generation = 0, std::uint64_t value = 0,
              std::string_view method = {});
  Snapshot snapshot() const;

private:
  using Clock = std::chrono::steady_clock;
  const Clock::time_point started_ = Clock::now();
  std::atomic_bool enabled_ = false;
  std::atomic_uint64_t dropped_ = 0;
  mutable std::mutex mutex_;
  std::array<Entry, CAPACITY> entries_{};
  std::uint64_t written_ = 0;
};

std::expected<void, std::string> export_event_trace(const std::filesystem::path& path, const EventTrace::Snapshot& trace);

}  // namespace mitten
