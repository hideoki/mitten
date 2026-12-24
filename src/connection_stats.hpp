#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace mitten {

struct RpcRequestSample {
  std::int64_t id = 0;
  std::string_view method;
  std::chrono::milliseconds age{};
};

struct RpcRequestStats {
  std::size_t count = 0;
  std::array<RpcRequestSample, 4> oldest{};
};

struct TransportQueueStats {
  std::size_t send_frames;
  std::size_t send_bytes;
  std::size_t receive_frames;
  std::size_t receive_bytes;
  int child_pid;
};

}  // namespace mitten
