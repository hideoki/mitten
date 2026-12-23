#include <gtest/gtest.h>

#include <deque>
#include <mitten/byte_frame_queue.hpp>
#include <optional>
#include <string>
#include <utility>

namespace mitten {
namespace {

TEST(ByteFrameQueue, PopsFramesInInsertionOrderIncludingEmptyFrames) {
  ByteFrameQueue queue;
  EXPECT_TRUE(queue.empty());
  EXPECT_EQ(queue.pop(), std::nullopt);

  std::string frame(4096, 'x');
  queue.push(std::move(frame));
  queue.push("");
  EXPECT_EQ(queue.size(), 2u);
  EXPECT_EQ(queue.bytes(), 4096u);

  EXPECT_EQ(queue.pop(), std::string(4096, 'x'));
  EXPECT_EQ(queue.size(), 1u);
  EXPECT_EQ(queue.bytes(), 0u);
  EXPECT_FALSE(queue.empty());
  EXPECT_EQ(queue.pop(), std::string{});
  EXPECT_TRUE(queue.empty());
  EXPECT_EQ(queue.bytes(), 0u);
}

TEST(ByteFrameQueue, DrainsUpToTheRequestedFrameCount) {
  ByteFrameQueue queue;
  queue.push("first");
  queue.push("");
  queue.push("last");

  EXPECT_TRUE(queue.drain(0).empty());
  EXPECT_EQ(queue.size(), 3u);
  EXPECT_EQ(queue.bytes(), 9u);

  const std::deque<std::string> first_batch{"first", ""};
  EXPECT_EQ(queue.drain(2), first_batch);
  EXPECT_EQ(queue.size(), 1u);
  EXPECT_EQ(queue.bytes(), 4u);

  EXPECT_EQ(queue.drain(10), std::deque<std::string>{"last"});
  EXPECT_TRUE(queue.empty());
  EXPECT_EQ(queue.bytes(), 0u);
  EXPECT_TRUE(queue.drain(0).empty());
}

TEST(ByteFrameQueue, ClearsFramesAndBytesAndCanBeReused) {
  ByteFrameQueue queue;
  queue.push("");
  queue.push("discard");
  queue.clear();
  EXPECT_TRUE(queue.empty());
  EXPECT_EQ(queue.bytes(), 0u);

  queue.push("new");
  EXPECT_EQ(queue.size(), 1u);
  EXPECT_EQ(queue.bytes(), 3u);
  EXPECT_EQ(queue.pop(), "new");
}

TEST(ByteFrameQueue, MovesFramesAndClearsTheSourceTotals) {
  ByteFrameQueue source;
  source.push("frame");
  source.push("");

  ByteFrameQueue moved(std::move(source));
  EXPECT_TRUE(source.empty());
  EXPECT_EQ(source.bytes(), 0u);
  EXPECT_EQ(moved.size(), 2u);
  EXPECT_EQ(moved.bytes(), 5u);

  source.push("replace");
  source = std::move(moved);
  EXPECT_TRUE(moved.empty());
  EXPECT_EQ(moved.bytes(), 0u);
  EXPECT_EQ(source.size(), 2u);
  EXPECT_EQ(source.bytes(), 5u);

  const std::deque<std::string> expected{"frame", ""};
  EXPECT_EQ(source.drain(2), expected);
}

}  // namespace
}  // namespace mitten
