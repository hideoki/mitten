#pragma once

#include <concepts>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace mitten::tui {

// The UI thread owns admission and consumption. The worker publishes a result before waking it.
template <typename Result>
class SingleFlightTask {
public:
  explicit SingleFlightTask(std::function<void()> notify) : notify_(std::move(notify)) {}

  [[nodiscard]] bool busy() const { return busy_; }

  template <typename Task>
  bool try_start(Task task) {
    if (busy_) return false;
    if (worker_.joinable()) worker_.join();
    worker_ = std::jthread([this, task = std::move(task)](std::stop_token stop) mutable {
      auto result = [&]() -> Result {
        if constexpr (std::invocable<Task&, std::stop_token>) {
          return task(std::move(stop));
        } else {
          return task();
        }
      }();
      {
        const std::lock_guard lock(mutex_);
        result_.emplace(std::move(result));
      }
      notify_();
    });
    busy_ = true;
    return true;
  }

  std::optional<Result> take_result() {
    if (!busy_) return {};
    const std::lock_guard lock(mutex_);
    if (!result_) return {};
    auto result = std::exchange(result_, std::nullopt);
    busy_ = false;
    return result;
  }

private:
  const std::function<void()> notify_;
  bool busy_ = false;
  std::mutex mutex_;
  std::optional<Result> result_;
  // Destruction requests stop and joins before releasing the result or the notifier.
  std::jthread worker_;
};

}  // namespace mitten::tui
