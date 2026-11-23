#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <mutex>
#include <string>
#include <thread>

#include "agent_config.hpp"

namespace mitten {

std::expected<void, std::string> run_interactive_command(AgentCommand command, std::string_view action,
                                                         const std::function<void()>& on_wait = {},
                                                         std::string_view cwd = {});

class StdioTransport {
public:
  struct Batch {
    std::deque<std::string> messages;
    std::string disconnect_reason;
    bool more = false;
  };

  StdioTransport(AgentCommand command, std::function<void()> wake_ui, std::string protocol_log_path = {},
                 std::uint64_t generation = 0);
  ~StdioTransport();

  bool send(std::string message);
  Batch drain(std::size_t limit = std::numeric_limits<std::size_t>::max());
  void stop();

private:
  void run(std::stop_token stop, AgentCommand command, const std::string& protocol_log_path);
  bool receive(std::string_view bytes, std::string& partial, int protocol_log);
  bool receive_queue_full();
  void stop_sending();
  void report_disconnect(std::string reason);

  std::function<void()> wake_ui_;
  const std::string log_prefix_;
  std::mutex mutex_;
  Batch incoming_;
  bool accepting_writes_ = true;
  std::deque<std::string> outgoing_;
  std::size_t incoming_bytes_ = 0;
  std::size_t outgoing_bytes_ = 0;
  std::jthread worker_;
};

}  // namespace mitten
