#include "tui_single_flight.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <memory>
#include <semaphore>
#include <stop_token>

namespace mitten::tui {
namespace {

using namespace std::chrono_literals;

TEST(SingleFlightTask, StaysBusyUntilTheNotifiedResultIsConsumed) {
  std::binary_semaphore finish{0};
  std::counting_semaphore<4> notified{0};
  SingleFlightTask<std::unique_ptr<int>> task([&] { notified.release(); });

  EXPECT_FALSE(task.busy());
  EXPECT_FALSE(task.take_result());
  ASSERT_TRUE(task.try_start([&, value = std::make_unique<int>(42)] mutable {
    EXPECT_TRUE(finish.try_acquire_for(5s));
    return std::move(value);
  }));
  EXPECT_TRUE(task.busy());
  EXPECT_FALSE(task.take_result());
  EXPECT_FALSE(task.try_start([] { return std::make_unique<int>(99); }));
  finish.release();

  ASSERT_TRUE(notified.try_acquire_for(5s));
  EXPECT_TRUE(task.busy());
  EXPECT_FALSE(task.try_start([] { return std::make_unique<int>(99); }));
  auto result = task.take_result();
  ASSERT_TRUE(result && *result);
  EXPECT_EQ(**result, 42);
  EXPECT_FALSE(task.take_result());
  EXPECT_FALSE(task.busy());

  ASSERT_TRUE(task.try_start([] { return std::make_unique<int>(7); }));
  ASSERT_TRUE(notified.try_acquire_for(5s));
  result = task.take_result();
  ASSERT_TRUE(result && *result);
  EXPECT_EQ(**result, 7);
  EXPECT_FALSE(task.take_result());
}

TEST(SingleFlightTask, DestructionRequestsStopAndWaitsForNotification) {
  bool stopped = false;
  bool notified = false;
  {
    SingleFlightTask<int> task([&] { notified = true; });
    ASSERT_TRUE(task.try_start([&](std::stop_token stop) {
      std::binary_semaphore cancelled{0};
      const std::stop_callback callback(stop, [&] { cancelled.release(); });
      stopped = cancelled.try_acquire_for(5s);
      return 1;
    }));
  }
  EXPECT_TRUE(stopped);
  EXPECT_TRUE(notified);
}

TEST(SingleFlightTask, DestructionLetsWorkWithoutAStopTokenFinish) {
  bool finished = false;
  bool notified = false;
  {
    SingleFlightTask<int> task([&] { notified = true; });
    ASSERT_TRUE(task.try_start([&] {
      finished = true;
      return 1;
    }));
  }
  EXPECT_TRUE(finished);
  EXPECT_TRUE(notified);
}

}  // namespace
}  // namespace mitten::tui
