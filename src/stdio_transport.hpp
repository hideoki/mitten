#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <limits>
#include <mitten/byte_frame_queue.hpp>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

#include "agent_config.hpp"
#include "connection_stats.hpp"

namespace mitten {

class StdioTransport {
public:
  static constexpr std::size_t MAX_FRAME_BYTES = 8 * 1024 * 1024;

  struct JobControl {
    int stop_signal = 0;  // A zero signal denotes continuation.
  };

  struct Batch {
    std::deque<std::string> messages;
    std::string disconnect_reason;
    bool more = false;
    std::optional<JobControl> job_control{};
  };

  using QueueStats = TransportQueueStats;
  enum class SendError { Closed, QueueFull, FrameTooLarge };

  StdioTransport(AgentCommand command, std::function<void()> wake_ui, std::string protocol_log_path = {},
                 std::uint64_t generation = 0);
  ~StdioTransport();

  std::expected<void, SendError> send(std::string message);
  Batch drain(std::size_t limit = std::numeric_limits<std::size_t>::max());
  std::optional<QueueStats> try_queue_stats();
  // Asks the worker to close the agent's input and end the child. The destructor waits for it.
  void request_stop();
  void stop();

private:
  void run(std::stop_token stop, AgentCommand command, const std::string& protocol_log_path);
  bool receive(std::string_view bytes, std::string& partial, int protocol_log);
  bool receive_queue_full();
  void stop_sending();
  void report_disconnect(std::string reason);
  void report_job_control(JobControl event);

  std::function<void()> wake_ui_;
  const std::uint64_t generation_;
  std::mutex mutex_;
  ByteFrameQueue incoming_;
  std::string disconnect_reason_;
  std::optional<JobControl> job_control_;
  bool accepting_writes_ = true;
  ByteFrameQueue outgoing_;
  int child_pid_ = 0;
  std::jthread worker_;
};

}  // namespace mitten
