#include "stdio_transport.hpp"

#include <gtest/gtest.h>
#include <sys/stat.h>

#if defined(__APPLE__)
#include <sys/acl.h>
#endif

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <semaphore>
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

TEST(StdioTransport, DrainsFinalOutputAfterTheAgentClosesItsInput) {
  constexpr std::size_t OUTPUT_SIZE = 128 * 1024;
  std::atomic<bool> first_wake = true;
  std::binary_semaphore request_queued{0};
  StdioTransport transport(
      {.argv = {"/bin/sh", "-c",
                R"(exec 0<&-; printf 'ready\n'; head -c "$1" /dev/zero | tr '\000' x; printf '\n')",
                "sh", std::to_string(OUTPUT_SIZE)}},
      [&] {
        // Queue a write while the worker is still publishing the first frame.
        if (first_wake.exchange(false)) {
          request_queued.try_acquire_for(3s);
        }
      });
  const auto ready = collect(transport, 1);
  const bool queued = transport.send("request");
  request_queued.release();
  ASSERT_EQ(ready.messages, std::deque<std::string>{"ready"});
  ASSERT_TRUE(queued);

  const auto result = collect(transport, 0, true);
  ASSERT_EQ(result.messages.size(), 1);
  EXPECT_EQ(result.messages.front(), std::string(OUTPUT_SIZE, 'x'));
  EXPECT_TRUE(result.disconnect_reason.contains("Write to agent:"));
  EXPECT_FALSE(transport.send("after disconnect"));
}

TEST(StdioTransport, PreservesFrameOrderAcrossPartialReadsAndWrites) {
  StdioTransport transport({.argv = {"/bin/cat"}}, [] {});
  const std::string large(128 * 1024, 'x');
  ASSERT_TRUE(transport.send(large));
  ASSERT_TRUE(transport.send(""));
  ASSERT_TRUE(transport.send("next"));

  const auto batch = collect(transport, 2);
  const std::deque<std::string> expected{large, "next"};
  EXPECT_EQ(batch.messages, expected);
  EXPECT_TRUE(batch.disconnect_reason.empty());
}

TEST(StdioTransport, DrainsDelayedOutputAfterTheAgentClosesItsInput) {
  StdioTransport transport(
      {.argv = {"/bin/sh", "-c",
                "exec 0<&-; printf 'ready\\n'; sleep 0.4; printf 'first'; sleep 0.4; printf ' final';"
                " sleep 0.4; printf ' response\\n'; exit 7"}},
      [] {});
  ASSERT_EQ(collect(transport, 1).messages, std::deque<std::string>{"ready"});
  ASSERT_TRUE(transport.send("request"));
  const auto result = collect(transport, 0, true);
  EXPECT_EQ(result.messages, std::deque<std::string>{"first final response"});
  EXPECT_TRUE(result.disconnect_reason.contains("Write to agent:"));
  EXPECT_TRUE(result.disconnect_reason.contains("exit 7"));
}

class ProtocolLog : public testing::Test {
protected:
  void SetUp() override {
    auto path = (std::filesystem::temp_directory_path() / "mitten-protocol-log.XXXXXX").string();
    ASSERT_NE(mkdtemp(path.data()), nullptr);
    directory = path;
  }

  void TearDown() override {
    std::error_code error;
    std::filesystem::remove_all(directory, error);
  }

  std::filesystem::path directory;
};

TEST_F(ProtocolLog, AppendsCompleteFramesInBothDirectionsAcrossConnections) {
  const auto path = directory / "agent traffic.log";
  const std::string request =
      R"({"jsonrpc":"2.0","method":"fixture","params":{"text":")" + std::string(128 * 1024, 'x') + R"("}})";
  const auto contents = [&] {
    std::ifstream input(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(input), {});
  };
  const auto exchange = "-> " + request + "\n<- " + request + '\n';
  {
    StdioTransport transport({.argv = {"/bin/cat"}}, [] {}, path.string());
    ASSERT_TRUE(transport.send(request));
    ASSERT_EQ(collect(transport, 1).messages, std::deque<std::string>{request});
    EXPECT_TRUE(contents() == exchange);
  }
  struct stat info{};
  ASSERT_EQ(stat(path.c_str(), &info), 0);
  EXPECT_EQ(info.st_mode & (S_IRWXG | S_IRWXO), 0);
  {
    StdioTransport transport(
        {.argv = {"/bin/sh", "-c", R"(printf '\ninvalid JSON\npartial'; printf 'fixture stderr\n' >&2)"}}, [] {},
        path.string());
    const auto batch = collect(transport, 1, true);
    EXPECT_EQ(batch.messages, std::deque<std::string>{"invalid JSON"});
    EXPECT_TRUE(batch.disconnect_reason.contains("fixture stderr"));
  }
  EXPECT_TRUE(contents() == exchange + "<- invalid JSON\n");
}

TEST_F(ProtocolLog, RefusesUnsafeExistingLogBeforeSpawningTheAgent) {
  const auto path = directory / "existing.log";
  const auto started = directory / "started";
  std::ofstream(path) << "Existing contents\n";
  for (const auto mode : {0640, 0604}) {
    ASSERT_EQ(chmod(path.c_str(), mode), 0);
    StdioTransport transport({.argv = {"/bin/sh", "-c", R"(touch "$1"; printf 'sensitive\n')", "sh", started.string()}},
                             [] {}, path.string());
    const auto batch = collect(transport, 0, true);
    EXPECT_TRUE(batch.disconnect_reason.contains("Unsafe protocol log"));
    EXPECT_FALSE(std::filesystem::exists(started));
    std::ifstream input(path);
    EXPECT_EQ(std::string(std::istreambuf_iterator<char>(input), {}), "Existing contents\n");
    struct stat info{};
    ASSERT_EQ(stat(path.c_str(), &info), 0);
    EXPECT_EQ(info.st_mode & 0777, mode);
  }
}

#if defined(__APPLE__)
TEST_F(ProtocolLog, RefusesAnExtendedAclEvenWithOwnerOnlyMode) {
  const auto path = directory / "extended.log";
  std::ofstream(path) << "Existing contents\n";
  ASSERT_EQ(chmod(path.c_str(), 0600), 0);
  const auto acl = acl_from_text("!#acl 1\ngroup:ABCDEFAB-CDEF-ABCD-EFAB-CDEF0000000C:everyone:12:allow:read\n");
  ASSERT_NE(acl, nullptr);
  const int set = acl_set_file(path.c_str(), ACL_TYPE_EXTENDED, acl);
  acl_free(acl);
  ASSERT_EQ(set, 0);
  struct stat info{};
  ASSERT_EQ(stat(path.c_str(), &info), 0);
  ASSERT_EQ(info.st_mode & 0777, 0600);

  StdioTransport transport({.argv = {"/bin/cat"}}, [] {}, path.string());
  EXPECT_TRUE(collect(transport, 0, true).disconnect_reason.contains("Unsafe protocol log"));
}
#endif

TEST_F(ProtocolLog, ReportsAnUnwritablePathBeforeSpawningTheAgent) {
  const auto path = directory / "missing" / "protocol.log";
  const auto started = directory / "started";
  StdioTransport transport({.argv = {"/bin/sh", "-c", R"(touch "$1")", "sh", started.string()}}, [] {}, path.string());
  const auto batch = collect(transport, 0, true);
  EXPECT_TRUE(batch.disconnect_reason.contains("Open protocol log " + path.string()));
  EXPECT_FALSE(std::filesystem::exists(started));
  EXPECT_FALSE(transport.send("request"));
}

TEST(StdioTransport, KeepsCompleteFramesBeforeAnOversizedMessage) {
  StdioTransport transport(
      {.argv = {"/bin/sh", "-c", "printf 'valid\\n'; head -c 8388609 /dev/zero"}}, [] {});
  const auto result = collect(transport, 0, true);
  EXPECT_EQ(result.messages, std::deque<std::string>{"valid"});
  EXPECT_TRUE(result.disconnect_reason.contains("exceeded its size limit"));
  EXPECT_FALSE(transport.send("after overflow"));
}

TEST(StdioTransport, ResumesReadingWhenTheConsumerDrainsABurst) {
  constexpr std::size_t COUNT = 24'000;
  StdioTransport transport(
      {.argv = {"/usr/bin/awk", "BEGIN {for (i = 0; i < 24000; ++i) print i}"}}, [] {});
  std::this_thread::sleep_for(200ms);
  const auto batch = collect(transport, COUNT, true);
  ASSERT_EQ(batch.messages.size(), COUNT);
  for (std::size_t i = 0; i < COUNT; ++i) ASSERT_EQ(batch.messages[i], std::to_string(i));
  EXPECT_TRUE(batch.disconnect_reason.contains("exit 0"));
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
