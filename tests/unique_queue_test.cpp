#include <gtest/gtest.h>

#include <mitten/unique_queue.hpp>
#include <optional>
#include <stdexcept>

namespace mitten {
namespace {

TEST(UniqueQueue, PopsInFirstPushOrderAndIgnoresDuplicates) {
  UniqueQueue<int> queue;
  EXPECT_TRUE(queue.empty());
  EXPECT_EQ(queue.pop(), std::nullopt);

  EXPECT_TRUE(queue.push(3));
  EXPECT_TRUE(queue.push(1));
  EXPECT_FALSE(queue.push(3));
  EXPECT_TRUE(queue.push(2));
  EXPECT_FALSE(queue.push(1));
  EXPECT_EQ(queue.size(), 3U);

  // A duplicate push keeps the original position rather than moving the value to the back.
  EXPECT_EQ(queue.pop(), 3);
  EXPECT_EQ(queue.pop(), 1);
  EXPECT_EQ(queue.pop(), 2);
  EXPECT_TRUE(queue.empty());
  EXPECT_EQ(queue.pop(), std::nullopt);
}

TEST(UniqueQueue, PopAllowsTheValueToBeQueuedAgain) {
  UniqueQueue<int> queue;
  ASSERT_TRUE(queue.push(7));
  ASSERT_TRUE(queue.push(8));
  EXPECT_EQ(queue.pop(), 7);
  EXPECT_EQ(queue.size(), 1U);

  EXPECT_TRUE(queue.push(7));
  EXPECT_FALSE(queue.push(8));
  EXPECT_EQ(queue.size(), 2U);
  EXPECT_EQ(queue.pop(), 8);
  EXPECT_EQ(queue.pop(), 7);
  EXPECT_TRUE(queue.empty());
}

// Copies throw once the countdown reaches zero, so a test can fail the second copy that a push makes.
struct Fragile {
  static inline int copies_until_throw = -1;

  int value;

  explicit Fragile(int value) : value(value) {}
  Fragile(const Fragile& other) : value(other.value) {
    if (copies_until_throw == 0) {
      copies_until_throw = -1;
      throw std::runtime_error("copy failed");
    }
    if (copies_until_throw > 0) --copies_until_throw;
  }
  Fragile(Fragile&&) noexcept = default;
  Fragile& operator=(const Fragile&) = default;
  Fragile& operator=(Fragile&&) noexcept = default;

  friend bool operator<(const Fragile& left, const Fragile& right) { return left.value < right.value; }
};

TEST(UniqueQueue, FailedPushLeavesMembershipConsistent) {
  UniqueQueue<Fragile> queue;
  ASSERT_TRUE(queue.push(Fragile{1}));

  // The membership copy succeeds and the queue copy throws.
  Fragile::copies_until_throw = 1;
  EXPECT_THROW(queue.push(Fragile{2}), std::runtime_error);
  Fragile::copies_until_throw = -1;
  EXPECT_EQ(queue.size(), 1U);

  // The failed value is not treated as queued.
  EXPECT_TRUE(queue.push(Fragile{2}));
  EXPECT_EQ(queue.pop()->value, 1);
  EXPECT_EQ(queue.pop()->value, 2);
  EXPECT_TRUE(queue.empty());
}

}  // namespace
}  // namespace mitten
