#pragma once

#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace mitten {

class StdioTransport {
public:
  struct Batch {
    std::deque<std::string> messages;
    std::string disconnect_reason;
  };

  StdioTransport(std::vector<std::string> command, std::function<void()> wake_ui);
  ~StdioTransport();

  bool send(std::string message);
  Batch drain();

private:
  void run(std::stop_token stop, std::vector<std::string> command);
  bool receive(std::string_view bytes, std::string& partial);
  void disconnect(std::string reason);

  std::function<void()> wake_ui_;
  std::mutex mutex_;
  Batch incoming_;
  bool connected_ = true;
  std::deque<std::string> outgoing_;
  std::size_t incoming_bytes_ = 0;
  std::size_t outgoing_bytes_ = 0;
  std::jthread worker_;
};

}  // namespace mitten
