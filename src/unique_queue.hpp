#pragma once

#include <cstddef>
#include <deque>
#include <functional>
#include <optional>
#include <set>
#include <utility>

namespace mitten {

// A FIFO queue that holds each value at most once. A push of a queued value is ignored and keeps its position; a pop
// makes the value pushable again. The queue is not thread-safe: its owner provides synchronization.
template <class T, class Compare = std::less<T>>
class UniqueQueue {
public:
  // Returns false when the value is already queued.
  bool push(const T& value) {
    const auto [member, inserted] = members_.insert(value);
    if (!inserted) return false;
    try {
      order_.push_back(value);
    } catch (...) {
      members_.erase(member);
      throw;
    }
    return true;
  }

  std::optional<T> pop() {
    if (order_.empty()) return std::nullopt;
    auto member = members_.extract(order_.front());
    order_.pop_front();
    return std::move(member.value());
  }

  bool empty() const noexcept { return order_.empty(); }
  std::size_t size() const noexcept { return order_.size(); }

private:
  std::deque<T> order_;
  std::set<T, Compare> members_;
};

}  // namespace mitten
