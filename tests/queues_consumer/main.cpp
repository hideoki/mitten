#include <mitten/byte_frame_queue.hpp>
#include <mitten/unique_queue.hpp>

// The queue tests in the main suite cover the full behavior. This only shows that both headers work on their own.
int main() {
  mitten::UniqueQueue<int> values;
  const bool unique = values.push(2) && values.push(1) && !values.push(2) && values.pop() == 2 && values.push(2) &&
                      values.pop() == 1 && values.pop() == 2 && values.empty();

  mitten::ByteFrameQueue frames;
  frames.push("first");
  frames.push("last");
  const bool partial = frames.drain(1).front() == "first" && frames.bytes() == 4;
  const bool full = frames.drain(1).front() == "last" && frames.bytes() == 0 && frames.empty();

  return unique && partial && full ? 0 : 1;
}
