#include "event_trace.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <thread>

namespace mitten {
namespace {

using Kind = EventTrace::Kind;

TEST(EventTrace, RetainsTheNewestEventsAndCountsOverwrites) {
  EventTrace trace;
  trace.record(Kind::Dispatch);
  EXPECT_TRUE(trace.snapshot().entries.empty());
  trace.set_enabled(true);
  for (std::size_t i = 1; i <= EventTrace::CAPACITY + 5; ++i)
    trace.record(Kind::RpcSent, 2, 4, i, "session/prompt");
  trace.set_enabled(false);
  trace.record(Kind::RpcSent, 2, 4, 1000, "session/prompt");
  const auto snapshot = trace.snapshot();
  EXPECT_FALSE(snapshot.enabled);
  ASSERT_EQ(snapshot.entries.size(), EventTrace::CAPACITY);
  EXPECT_EQ(snapshot.overwritten, 5u);
  EXPECT_EQ(snapshot.dropped, 0u);
  EXPECT_EQ(snapshot.entries.front().sequence, 6u);
  EXPECT_EQ(snapshot.entries.front().value, 6u);
  EXPECT_EQ(snapshot.entries.back().sequence, EventTrace::CAPACITY + 5);
  EXPECT_EQ(snapshot.entries.back().method, "session/prompt");
  EXPECT_TRUE(std::ranges::is_sorted(snapshot.entries, {}, &EventTrace::Entry::elapsed));
}

TEST(EventTrace, NamesOnlyKnownRequestMethods) {
  for (const std::string_view method :
       {"session/options", "session/set_config_option", "tool_call/cancel", "terminal/cancel"})
    EXPECT_EQ(diagnostic_rpc_method(method), method);
  EXPECT_EQ(diagnostic_rpc_method("private/method"), "other");
}

TEST(EventTrace, SerializesConcurrentEventsAndCountsContendedProducers) {
  EventTrace trace;
  trace.set_enabled(true);
  constexpr std::size_t EVENTS_PER_THREAD = 1000;
  const auto produce = [&] {
    for (std::size_t i = 0; i < EVENTS_PER_THREAD; ++i)
      trace.record(Kind::AgentRequest, 3, 4, 0, "unexpected-private-method");
  };
  std::thread first(produce), second(produce);
  first.join();
  second.join();

  const auto snapshot = trace.snapshot();
  ASSERT_FALSE(snapshot.entries.empty());
  EXPECT_EQ(snapshot.entries.size() + snapshot.overwritten + snapshot.dropped, 2 * EVENTS_PER_THREAD);
  EXPECT_TRUE(std::ranges::is_sorted(snapshot.entries, {}, &EventTrace::Entry::elapsed));
  auto sequence = snapshot.entries.front().sequence;
  for (const auto& entry : snapshot.entries) {
    EXPECT_EQ(entry.sequence, sequence++);
    EXPECT_EQ(entry.method, "other");
  }
}

}  // namespace
}  // namespace mitten
