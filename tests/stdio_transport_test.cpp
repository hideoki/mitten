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
#include <regex>
#include <semaphore>
#include <string_view>
#include <thread>

#include "json_rpc.hpp"

namespace mitten {
namespace log_test {

struct LogRecord {
  std::string timestamp;
  std::uint64_t generation = 0;
  std::string direction;
  glz::raw_json message;
};

}  // namespace log_test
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
  const auto closed = transport.send("after exit");
  ASSERT_FALSE(closed);
  EXPECT_EQ(closed.error(), StdioTransport::SendError::Closed);
}

TEST(StdioTransport, ReportsSpawnFailure) {
  std::binary_semaphore wake{0};
  StdioTransport transport({.argv = {"/nonexistent/mitten-fixture"}}, [&] { wake.release(); });
  ASSERT_TRUE(wake.try_acquire_for(3s));
  const auto batch = transport.drain(0);
  EXPECT_FALSE(batch.more);
  EXPECT_NE(batch.disconnect_reason.find("Start /nonexistent/mitten-fixture"), std::string::npos);
  EXPECT_FALSE(transport.send("after failed spawn"));
}

TEST(StdioTransport, ReportsAnIncompleteMessageAtEof) {
  StdioTransport transport({.argv = {"/bin/sh", "-c", "printf partial"}}, [] {});
  const auto batch = collect(transport, 0, true);
  EXPECT_TRUE(batch.messages.empty());
  EXPECT_NE(batch.disconnect_reason.find("during a JSON-RPC message"), std::string::npos);
}

TEST(StdioTransport, HoldsDisconnectUntilBoundedDrainConsumesAllFrames) {
  std::counting_semaphore<> wakes{0};
  StdioTransport transport({.argv = {"/bin/sh", "-c", "printf 'first\\nsecond\\n\\npartial'"}},
                           [&] { wakes.release(); });
  ASSERT_TRUE(wakes.try_acquire_for(3s));
  ASSERT_TRUE(wakes.try_acquire_for(3s));

  const auto zero = transport.drain(0);
  EXPECT_TRUE(zero.messages.empty());
  EXPECT_TRUE(zero.more);
  EXPECT_TRUE(zero.disconnect_reason.empty());

  const auto first = transport.drain(1);
  EXPECT_EQ(first.messages, std::deque<std::string>{"first"});
  EXPECT_TRUE(first.more);
  EXPECT_TRUE(first.disconnect_reason.empty());

  const auto remaining = transport.try_queue_stats();
  ASSERT_TRUE(remaining);
  EXPECT_EQ(remaining->receive_frames, 1u);
  EXPECT_EQ(remaining->receive_bytes, 6u);

  const auto last = transport.drain(1);
  EXPECT_EQ(last.messages, std::deque<std::string>{"second"});
  EXPECT_FALSE(last.more);
  EXPECT_TRUE(last.disconnect_reason.contains("during a JSON-RPC message"));
  EXPECT_TRUE(transport.drain(0).disconnect_reason.empty());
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
  const auto queued = transport.send("request");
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

std::expected<log_test::LogRecord, std::string> read_log_record(std::istream& input) {
  std::string line;
  if (!std::getline(input, line) || input.eof()) return std::unexpected("Missing newline-terminated log record");
  return rpc::read<log_test::LogRecord>(line);
}

TEST_F(ProtocolLog, AppendsCompleteFramesInBothDirectionsAcrossConnections) {
  const auto path = directory / "agent traffic.log";
  const std::string request =
      R"( {"jsonrpc": "2.0", "method": "fixture", "extra": [9007199254740993, "two  spaces\t\"\\"]})"
      "\r";
  constexpr std::string_view MESSAGE =
      R"({"jsonrpc":"2.0","method":"fixture","extra":[9007199254740993,"two  spaces\t\"\\"]})";
  for (const auto generation : {0u, 72u}) {
    StdioTransport transport({.argv = {"/bin/cat"}}, [] {}, path.string(), generation);
    ASSERT_TRUE(transport.send(request));
    ASSERT_EQ(collect(transport, 1).messages, std::deque<std::string>{request});
  }
  struct stat info{};
  ASSERT_EQ(stat(path.c_str(), &info), 0);
  EXPECT_EQ(info.st_mode & (S_IRWXG | S_IRWXO), 0);

  std::ifstream input(path, std::ios::binary);
  const std::regex timestamp(R"(\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}\.\d{6}Z)");
  for (const auto generation : {0u, 72u}) {
    for (const auto* direction : {"send", "recv"}) {
      const auto record = read_log_record(input);
      ASSERT_TRUE(record) << record.error();
      EXPECT_TRUE(std::regex_match(record->timestamp, timestamp)) << record->timestamp;
      EXPECT_EQ(record->generation, generation);
      EXPECT_EQ(record->direction, direction);
      EXPECT_EQ(record->message.str, MESSAGE);
    }
  }
  EXPECT_EQ(input.peek(), std::char_traits<char>::eof());
}

TEST_F(ProtocolLog, EscapesMalformedFramesAndOmitsUnterminatedOutput) {
  const auto path = directory / "protocol.log";
  const std::string malformed = "{\"text\":\"日本語\t\\\r\x01\"}";
  const std::string embedded_nul("{}\0tail", 7);
  const std::string invalid_utf8 = "{\"text\":\"\xff\x80\"}";
  const std::deque<std::string> frames{
      malformed,
      embedded_nul,
      "{} trailing",
      R"({"text":"\uD800"})",
      "{\"partial\":",
      " \t\r",
      invalid_utf8,
  };
  StdioTransport transport(
      {.argv = {"/bin/sh", "-c", R"(printf '\n'; head -n "$1"; printf partial; printf 'fixture stderr\n' >&2)", "sh",
                std::to_string(frames.size())}},
      [] {}, path.string(), 9);
  for (const auto& frame : frames) ASSERT_TRUE(transport.send(frame));
  const auto batch = collect(transport, frames.size(), true);
  ASSERT_EQ(batch.messages, frames);
  EXPECT_TRUE(batch.disconnect_reason.contains("during a JSON-RPC message"));
  EXPECT_TRUE(batch.disconnect_reason.contains("fixture stderr"));

  auto sent = frames;
  sent.back() = "{\"text\":\"\xc3\xbf\xc2\x80\"}";
  std::deque<std::string> received{sent};
  received.emplace_front();
  std::ifstream input(path, std::ios::binary);
  std::size_t send_index = 0;
  std::size_t recv_index = 0;
  for (std::size_t i = 0; i < sent.size() + received.size(); ++i) {
    const auto record = read_log_record(input);
    ASSERT_TRUE(record) << record.error();
    EXPECT_EQ(record->generation, 9u);
    const auto message = rpc::read<std::string>(record->message.str);
    ASSERT_TRUE(message) << message.error();
    if (record->direction == "send") {
      ASSERT_LT(send_index, sent.size());
      EXPECT_EQ(*message, sent[send_index++]);
    } else {
      ASSERT_EQ(record->direction, "recv");
      ASSERT_LT(recv_index, received.size());
      EXPECT_EQ(*message, received[recv_index++]);
    }
  }
  EXPECT_EQ(input.peek(), std::char_traits<char>::eof());
}

TEST_F(ProtocolLog, KeepsConcurrentLargeRecordsWhole) {
  const auto path = directory / "concurrent.log";
  StdioTransport first({.argv = {"/bin/cat"}}, [] {}, path.string(), 1);
  StdioTransport second({.argv = {"/bin/cat"}}, [] {}, path.string(), 2);
  const auto request = [](char fill) {
    return R"({"jsonrpc":"2.0","method":"fixture","params":{"text":")" + std::string(128 * 1024, fill) + R"("}})";
  };
  const auto first_request = request('a');
  const auto second_request = request('b');
  constexpr std::size_t COUNT = 8;
  for (std::size_t i = 0; i < COUNT; ++i) {
    ASSERT_TRUE(first.send(first_request));
    ASSERT_TRUE(second.send(second_request));
  }
  ASSERT_EQ(collect(first, COUNT).messages.size(), COUNT);
  ASSERT_EQ(collect(second, COUNT).messages.size(), COUNT);

  std::ifstream input(path, std::ios::binary);
  std::size_t counts[2][2]{};
  for (std::size_t i = 0; i < 4 * COUNT; ++i) {
    const auto record = read_log_record(input);
    ASSERT_TRUE(record) << record.error();
    ASSERT_TRUE(record->generation == 1 || record->generation == 2);
    ASSERT_TRUE(record->direction == "send" || record->direction == "recv");
    ++counts[record->generation - 1][record->direction == "recv"];
    EXPECT_TRUE(record->message.str == (record->generation == 1 ? first_request : second_request));
  }
  for (const auto& [sent, received] : counts) {
    EXPECT_EQ(sent, COUNT);
    EXPECT_EQ(received, COUNT);
  }
  EXPECT_EQ(input.peek(), std::char_traits<char>::eof());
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
