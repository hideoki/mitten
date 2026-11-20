#include "stdio_transport.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <string_view>
#include <thread>

namespace mitten {
namespace {

using namespace std::chrono_literals;

StdioTransport::Batch collect(StdioTransport& transport, std::size_t count, bool disconnected = false) {
  StdioTransport::Batch result;
  const auto deadline = std::chrono::steady_clock::now() + 3s;
  while (std::chrono::steady_clock::now() < deadline) {
    auto batch = transport.drain();
    for (auto& message : batch.messages) {
      result.messages.push_back(std::move(message));
    }
    if (!batch.disconnect_reason.empty()) {
      result.disconnect_reason = std::move(batch.disconnect_reason);
    }
    if (result.messages.size() >= count && (!disconnected || !result.disconnect_reason.empty())) {
      break;
    }
    std::this_thread::sleep_for(5ms);
  }
  return result;
}

TEST(StdioTransport, KeepsArgumentsAndFramesIntactAndSeparatesStderr) {
  std::atomic<int> wakes = 0;
  StdioTransport transport(
      {.argv =
           {"/bin/sh", "-c",
            R"(IFS= read -r line; printf '%s' "$line"; printf '%s\n%s\n' "$1" "$2"; printf 'fixture log\n' >&2; exit 7)",
            "sh", " a b ", "--agent-flag"}},
      [&] { ++wakes; });
  ASSERT_TRUE(transport.send("input"));
  const auto batch = collect(transport, 2, true);
  const std::deque<std::string> expected{"input a b ", "--agent-flag"};
  EXPECT_EQ(batch.messages, expected);
  EXPECT_NE(batch.disconnect_reason.find("exit 7"), std::string::npos);
  EXPECT_NE(batch.disconnect_reason.find("fixture log"), std::string::npos);
  EXPECT_GT(wakes.load(), 0);
  EXPECT_FALSE(transport.send("after exit"));
}

TEST(StdioTransport, ReportsSpawnFailure) {
  StdioTransport transport({.argv = {"/nonexistent/mitten-fixture"}}, [] {});
  const auto batch = collect(transport, 0, true);
  EXPECT_NE(batch.disconnect_reason.find("Start /nonexistent/mitten-fixture"), std::string::npos);
  EXPECT_FALSE(transport.send("after failed spawn"));
}

TEST(StdioTransport, ReportsAnIncompleteMessageAtEof) {
  StdioTransport transport({.argv = {"/bin/sh", "-c", "printf partial"}}, [] {});
  const auto batch = collect(transport, 0, true);
  EXPECT_TRUE(batch.messages.empty());
  EXPECT_NE(batch.disconnect_reason.find("during a JSON-RPC message"), std::string::npos);
}

TEST(StdioTransport, ReportsClosedAgentInputWithoutTerminatingTheClient) {
  StdioTransport transport(
      {.argv = {"/bin/sh", "-c", "exec 0<&-; printf 'ready\\n'; exec sleep 30"}}, [] {});
  ASSERT_EQ(collect(transport, 1).messages.size(), 1);
  ASSERT_TRUE(transport.send("request"));
  const auto batch = collect(transport, 0, true);
  EXPECT_TRUE(batch.disconnect_reason.contains("Write to agent:"));
}

TEST(StdioTransport, CapturesTheFinalStderrTailAfterStdoutCloses) {
  StdioTransport transport(
      {.argv = {"/bin/sh", "-c",
                "exec 1>&-; cat >/dev/null; head -c 131072 /dev/zero >&2; printf 'final diagnostic' >&2; exit 7"}},
      [] {});
  const auto batch = collect(transport, 0, true);
  EXPECT_TRUE(batch.disconnect_reason.contains("exit 7"));
  EXPECT_TRUE(batch.disconnect_reason.ends_with("final diagnostic"));
  EXPECT_LT(batch.disconnect_reason.size(), 4200u);
}

TEST(StdioTransport, StopsAnAgentWithABlockedInputPipe) {
  const auto start = std::chrono::steady_clock::now();
  {
    StdioTransport transport({.argv = {"/bin/sh", "-c", "trap '' TERM; printf 'ready\\n'; sleep 30"}}, [] {});
    ASSERT_EQ(collect(transport, 1).messages.size(), 1);
    ASSERT_TRUE(transport.send(std::string(1024 * 1024, 'x')));
  }
  EXPECT_LT(std::chrono::steady_clock::now() - start, 2s);
}

TEST(StdioTransport, OverridesEnvironmentForTheChild) {
  StdioTransport transport(
      {.argv = {"/bin/sh", "-c", R"(test -n "$PATH" && printf '%s\n' "$TERM" "$MITTEN_FIXTURE_VAR")"},
       .env = {{"TERM", "mitten-fixture-term"}, {"MITTEN_FIXTURE_VAR", "one = two"}}},
      [] {});
  const auto batch = collect(transport, 2, true);
  const std::deque<std::string> expected{"mitten-fixture-term", "one = two"};
  EXPECT_EQ(batch.messages, expected);
  EXPECT_NE(batch.disconnect_reason.find("exit 0"), std::string::npos);
}

}  // namespace
}  // namespace mitten
