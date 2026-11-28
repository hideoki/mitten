#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "agent_config.hpp"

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

  struct QueueStats {
    std::size_t send_frames;
    std::size_t send_bytes;
    std::size_t receive_frames;
    std::size_t receive_bytes;
    int child_pid;
  };

  StdioTransport(AgentCommand command, std::function<void()> wake_ui, std::string protocol_log_path = {},
                 std::uint64_t generation = 0);
  ~StdioTransport();

  bool send(std::string message);
  Batch drain(std::size_t limit = std::numeric_limits<std::size_t>::max());
  std::optional<QueueStats> try_queue_stats();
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
  Batch incoming_;
  bool accepting_writes_ = true;
  std::deque<std::string> outgoing_;
  std::size_t incoming_bytes_ = 0;
  std::size_t outgoing_bytes_ = 0;
  int child_pid_ = 0;
  std::jthread worker_;
};

}  // namespace mitten
