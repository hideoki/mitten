#pragma once

#include <cstddef>
#include <deque>
#include <optional>
#include <string>
#include <utility>

namespace mitten {

class ByteFrameQueue {
public:
  ByteFrameQueue() = default;
  ByteFrameQueue(ByteFrameQueue&& other) { swap(other); }
  ByteFrameQueue& operator=(ByteFrameQueue&& other) noexcept {
    if (this != &other) {
      clear();
      swap(other);
    }
    return *this;
  }

  bool empty() const noexcept { return frames_.empty(); }
  std::size_t size() const noexcept { return frames_.size(); }
  std::size_t bytes() const noexcept { return bytes_; }

  void push(std::string frame) {
    frames_.push_back(std::move(frame));
    bytes_ += frames_.back().size();
  }

  std::optional<std::string> pop() {
    if (empty()) return {};
    return take_front();
  }

  std::deque<std::string> drain(std::size_t limit) {
    std::deque<std::string> drained;
    if (size() <= limit) {
      drained.swap(frames_);
      bytes_ = 0;
    } else {
      drained.resize(limit);
      for (auto& frame : drained) frame = take_front();
    }
    return drained;
  }

  void clear() noexcept {
    frames_.clear();
    bytes_ = 0;
  }

private:
  std::string take_front() noexcept {
    auto frame = std::move(frames_.front());
    frames_.pop_front();
    bytes_ -= frame.size();
    return frame;
  }

  void swap(ByteFrameQueue& other) noexcept {
    frames_.swap(other.frames_);
    std::swap(bytes_, other.bytes_);
  }

  std::deque<std::string> frames_;
  std::size_t bytes_ = 0;
};

}  // namespace mitten
