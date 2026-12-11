// Measures how long a TUI command waits for the SessionManager executor while scripted agents load it.
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "session_manager.hpp"

namespace {

using namespace mitten;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using State = acp::SessionState;

constexpr auto PROBE_INTERVAL = 1ms;
constexpr auto WAIT_LIMIT = 120s;

void require(bool condition, std::string_view message) {
  if (!condition) throw std::runtime_error(std::string(message));
}

double micros(Clock::duration duration) { return std::chrono::duration<double, std::micro>(duration).count(); }

struct Samples {
  struct Span {
    Clock::time_point start;
    Clock::time_point end;
  };

  void add(Clock::time_point start, Clock::time_point end) {
    const std::lock_guard lock(mutex);
    values.push_back(micros(end - start));
    spans.push_back({start, end});
  }

  // The longest probe that was in flight when an event became visible to the reader thread.
  std::optional<double> longest_around(Clock::time_point observed, Clock::duration slack) {
    const std::lock_guard lock(mutex);
    std::optional<double> longest;
    for (const auto& span : spans) {
      if (span.start <= observed && span.end + slack >= observed)
        longest = std::max(longest.value_or(0), micros(span.end - span.start));
    }
    return longest;
  }

  void print(std::string_view name) {
    const std::lock_guard lock(mutex);
    require(!values.empty(), "A workload produced no samples.");
    std::ranges::sort(values);
    const auto percentile = [&](std::size_t p) { return values[(values.size() * p + 99) / 100 - 1]; };
    std::cout << std::format("latency {} samples={} p50_us={:.1f} p95_us={:.1f} p99_us={:.1f} max_us={:.1f}\n", name,
                             values.size(), percentile(50), percentile(95), percentile(99), values.back());
  }

  std::mutex mutex;
  std::vector<double> values;
  std::vector<Span> spans;
};

template <class Predicate>
std::shared_ptr<const SessionSnapshot> wait_for(const SessionManager& manager, Predicate predicate,
                                                SessionHandle handle = 0) {
  const auto deadline = Clock::now() + WAIT_LIMIT;
  do {
    auto snapshot = manager.snapshot(handle);
    if (snapshot && predicate(*snapshot)) return snapshot;
    require(!snapshot || snapshot->state() != State::Failed, "The session failed.");
    std::this_thread::sleep_for(1ms);
  } while (Clock::now() < deadline);
  throw std::runtime_error("Timed out waiting for a session state.");
}

bool is_ready(const SessionSnapshot& snapshot) { return snapshot.state() == State::Ready; }

// Reads publications as the UI does, so unread events do not accumulate in the publication store.
class Reader {
public:
  explicit Reader(SessionManager& manager) : manager_(manager) {
    manager_.subscribe([this] { pending_.store(true); });
    thread_ = std::jthread([this](std::stop_token stop) {
      while (!stop.stop_requested()) {
        if (pending_.exchange(false)) {
          for (const auto& [handle, publication] : manager_.read_all()) {
            if (publication.catalog_reply && !publication.catalog_reply->result && !catalog_failed_) {
              catalog_failed_ = Clock::now();
            }
          }
        }
        std::this_thread::sleep_for(1ms);
      }
    });
  }

  // Stops reading and returns when the reader first saw a failed catalog reply.
  std::optional<Clock::time_point> finish() {
    thread_ = {};
    return catalog_failed_;
  }
  ~Reader() {
    thread_ = {};
    manager_.subscribe({});
  }

private:
  SessionManager& manager_;
  std::atomic_bool pending_ = true;
  std::optional<Clock::time_point> catalog_failed_;
  std::jthread thread_;
};

// Repeatedly times a command that only reads executor state, so its latency is queue wait plus a constant.
class Probe {
public:
  Probe(SessionManager& manager, SessionTarget target, Samples& samples) {
    thread_ = std::jthread([&manager, target, &samples](std::stop_token stop) {
      while (!stop.stop_requested()) {
        const auto start = Clock::now();
        require(manager.connection_command(target).has_value(), "The probe command failed.");
        samples.add(start, Clock::now());
        std::this_thread::sleep_for(PROBE_INTERVAL);
      }
    });
  }

private:
  std::jthread thread_;
};

class Fixture {
public:
  explicit Fixture(std::string_view name)
      : directory_(std::filesystem::temp_directory_path() /
                   std::format("mitten-manager-bench-{}-{}", name, static_cast<long>(::getpid()))) {
    std::filesystem::remove_all(directory_);
    std::filesystem::create_directories(directory_);
  }
  ~Fixture() {
    std::error_code ignored;
    std::filesystem::remove_all(directory_, ignored);
  }

  std::string write(std::string_view name, const std::vector<std::string>& lines) const {
    const auto path = directory_ / name;
    std::ofstream file(path, std::ios::binary);
    for (const auto& line : lines) file << line << '\n';
    require(static_cast<bool>(file), "Could not write a fixture file.");
    return path.string();
  }

private:
  std::filesystem::path directory_;
};

std::string text_of(std::size_t bytes) { return std::string(bytes, 'x'); }

std::string agent_chunk(std::string_view session, std::size_t index, std::size_t bytes) {
  return std::format(
      R"({{"jsonrpc":"2.0","method":"session/update","params":{{"sessionId":"{}","update":{{"sessionUpdate":"agent_message_chunk","content":{{"type":"text","text":"{} {}"}}}}}}}})",
      session, index, text_of(bytes));
}

std::vector<std::string> replay_history(std::size_t turns, std::size_t bytes) {
  std::vector<std::string> lines;
  for (std::size_t turn = 0; turn < turns; ++turn) {
    lines.push_back(std::format(
        R"({{"jsonrpc":"2.0","method":"session/update","params":{{"sessionId":"s","update":{{"sessionUpdate":"user_message_chunk","content":{{"type":"text","text":"Prompt {}"}}}}}}}})",
        turn));
    for (std::size_t chunk = 0; chunk < 4; ++chunk) lines.push_back(agent_chunk("s", chunk, bytes));
    lines.push_back(std::format(
        R"({{"jsonrpc":"2.0","method":"session/update","params":{{"sessionId":"s","update":{{"sessionUpdate":"tool_call","toolCallId":"t{}","title":"Run checks","kind":"execute","status":"in_progress"}}}}}})",
        turn));
    lines.push_back(std::format(
        R"({{"jsonrpc":"2.0","method":"session/update","params":{{"sessionId":"s","update":{{"sessionUpdate":"tool_call_update","toolCallId":"t{}","status":"completed","content":[{{"type":"content","content":{{"type":"text","text":"{}"}}}}]}}}}}})",
        turn, text_of(bytes)));
  }
  return lines;
}

constexpr std::string_view INITIALIZE = R"(
  IFS= read -r init || exit 2
  printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"loadSession":true,"sessionCapabilities":{"list":{}}}}}'
)";

constexpr std::string_view NEW_SESSION = R"(
  IFS= read -r open || exit 3
  printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"s"}}'
)";

AgentCommand shell(std::string script, ConnectionMode mode = ConnectionMode::Shared) {
  return {{"/bin/sh", "-c", std::move(script)}, {}, {}, "bench", mode};
}

void idle(std::size_t samples_wanted) {
  SessionManager manager(
      shell(std::string(INITIALIZE) + std::string(NEW_SESSION) + "while IFS= read -r line; do :; done"), "/workspace",
      {}, {}, false);
  Reader reader(manager);
  manager.start(false);
  const auto target = wait_for(manager, is_ready)->target();
  Samples samples;
  {
    Probe probe(manager, target, samples);
    while (true) {
      std::this_thread::sleep_for(10ms);
      const std::lock_guard lock(samples.mutex);
      if (samples.values.size() >= samples_wanted) break;
    }
  }
  samples.print("idle");
}

// Streams one prompt reply as fast as the agent can write it.
void stream(std::size_t frames, std::size_t bytes) {
  const Fixture fixture("stream");
  std::vector<std::string> lines;
  for (std::size_t index = 0; index < frames; ++index) lines.push_back(agent_chunk("s", index, bytes));
  lines.push_back(R"({"jsonrpc":"2.0","id":3,"result":{"stopReason":"end_turn"}})");
  const auto path = fixture.write("stream.jsonl", lines);
  SessionManager manager(shell(std::string(INITIALIZE) + std::string(NEW_SESSION) +
                               std::format(R"(
    IFS= read -r prompt || exit 4
    cat '{}'
    while IFS= read -r line; do :; done
  )",
                                           path)),
                         "/workspace", {}, {}, false);
  Reader reader(manager);
  manager.start(false);
  const auto target = wait_for(manager, is_ready)->target();
  Samples samples;
  Clock::duration elapsed{};
  {
    Probe probe(manager, target, samples);
    const auto start = Clock::now();
    require(manager.submit_prompt(target, "Stream").value_or(false), "Could not submit the prompt.");
    wait_for(manager, is_ready);
    elapsed = Clock::now() - start;
  }
  std::cout << std::format("workload stream frames={} bytes={} duration_ms={:.1f} frames_per_s={:.0f}\n", frames, bytes,
                           micros(elapsed) / 1000, frames / (micros(elapsed) / 1e6));
  samples.print(std::format("stream-{}", bytes));
}

// Replays a saved session through session/load before the open completes.
void replay(std::size_t turns, std::size_t bytes) {
  const Fixture fixture("replay");
  auto lines = replay_history(turns, bytes);
  lines.push_back(R"({"jsonrpc":"2.0","id":2,"result":{}})");
  const auto path = fixture.write("replay.jsonl", lines);
  SessionManager manager(shell(std::string(INITIALIZE) + std::format(R"(
    IFS= read -r load || exit 3
    case "$load" in *'"method":"session/load"'*) ;; *) exit 4 ;; esac
    cat '{}'
    while IFS= read -r line; do :; done
  )",
                                                                     path)),
                         "/workspace", "s", {}, false);
  Reader reader(manager);
  Samples samples;
  Clock::duration elapsed{};
  {
    const auto start = Clock::now();
    manager.start(false);
    const auto target = wait_for(manager, [](const auto&) { return true; })->target();
    Probe probe(manager, target, samples);
    wait_for(manager, is_ready);
    elapsed = Clock::now() - start;
  }
  std::cout << std::format("workload replay frames={} bytes={} duration_ms={:.1f} frames_per_s={:.0f}\n", lines.size(),
                           bytes, micros(elapsed) / 1000, lines.size() / (micros(elapsed) / 1e6));
  samples.print(std::format("replay-{}", bytes));
}

// Expires an unanswered session/list while a prompt reply is still arriving, so the deadline drains the backlog.
void deadline(std::size_t frames, std::size_t bytes) {
  const Fixture fixture("deadline");
  std::vector<std::string> lines;
  for (std::size_t index = 0; index < frames; ++index) lines.push_back(agent_chunk("s", index, bytes));
  lines.push_back(R"({"jsonrpc":"2.0","id":3,"result":{"stopReason":"end_turn"}})");
  const auto path = fixture.write("deadline.jsonl", lines);
  // The agent waits for the list request, then writes the reply while the request is still pending.
  SessionManager manager(shell(std::string(INITIALIZE) + std::string(NEW_SESSION) +
                               std::format(R"(
    IFS= read -r prompt || exit 4
    IFS= read -r list || exit 5
    cat '{}'
    while IFS= read -r line; do :; done
  )",
                                           path)),
                         "/workspace", {}, {}, false, AgentDeadlines{.control = 50ms});
  Reader reader(manager);
  manager.start(false);
  const auto target = wait_for(manager, is_ready)->target();
  Samples samples;
  Clock::time_point start;
  Clock::time_point completed;
  {
    Probe probe(manager, target, samples);
    start = Clock::now();
    require(manager.submit_prompt(target, "Stream").value_or(false), "Could not submit the prompt.");
    require(manager.list_sessions(target, true).has_value(), "Could not list sessions.");
    wait_for(manager, is_ready);
    completed = Clock::now();
  }
  // The timed-out list reply is published after the expiry drain. Require it before the prompt completed, so the
  // deadline fired while the reply was still queued or arriving.
  const auto expired = reader.finish();
  require(expired.has_value(), "The session list request did not time out.");
  require(*expired < completed, "The session list request timed out only after the streamed reply finished.");
  // The reader polls every millisecond, so allow a few milliseconds between the probe's return and the observation.
  const auto waiting = samples.longest_around(*expired, 3ms);
  std::cout << std::format(
      "workload deadline frames={} bytes={} duration_ms={:.1f} expiry_seen_ms={:.1f} probe_at_expiry_us={}\n", frames,
      bytes, micros(completed - start) / 1000, micros(*expired - start) / 1000,
      waiting ? std::format("{:.1f}", *waiting) : std::string("none"));
  samples.print(std::format("deadline-{}", bytes));
}

// Closes a dedicated connection whose agent handles shutdown as described while another buffer issues commands.
void shutdown(std::string_view behavior) {
  std::string tail;
  if (behavior == "eof") {
    tail = "while IFS= read -r line; do :; done";
  } else if (behavior == "term") {
    // Ignores EOF but exits on SIGTERM.
    tail = "exec sleep 1000";
  } else if (behavior == "stubborn") {
    // Ignores EOF and SIGTERM, so only SIGKILL ends it.
    tail = "trap '' TERM; exec sleep 1000";
  } else {
    throw std::runtime_error("Unknown shutdown behavior.");
  }
  // Each buffer gets its own child, so the probe buffer stays usable while another connection stops.
  SessionManager manager(shell(std::string(INITIALIZE) + std::string(NEW_SESSION) + tail, ConnectionMode::PerSession),
                         "/workspace", {}, {}, false);
  Reader reader(manager);
  manager.start(false);
  const auto survivor = wait_for(manager, is_ready)->target();
  Samples closes;
  Samples samples;
  constexpr int ROUNDS = 10;
  for (int round = 0; round < ROUNDS; ++round) {
    const auto opened = manager.open(survivor, "/other");
    require(opened.has_value(), "Could not open a dedicated connection.");
    const auto closing = wait_for(manager, is_ready, *opened)->target();
    Probe probe(manager, survivor, samples);
    std::this_thread::sleep_for(20ms);
    const auto start = Clock::now();
    require(manager.close(closing).has_value(), "Could not close the buffer.");
    closes.add(start, Clock::now());
    std::this_thread::sleep_for(20ms);
  }
  closes.print(std::format("close-command-{}", behavior));
  samples.print(std::format("shutdown-{}", behavior));
}

}  // namespace

std::size_t argument(int argc, char** argv, int index, std::size_t fallback) {
  return argc > index ? std::stoul(argv[index]) : fallback;
}

int main(int argc, char** argv) {
  try {
    const std::string mode = argc > 1 ? argv[1] : "all";
    // Custom runs take a frame or turn count and a payload size in bytes.
    const bool custom = argc > 2;
    if (mode == "idle" || mode == "all") idle(2000);
    if (mode == "stream") {
      if (custom) {
        stream(argument(argc, argv, 2, 0), argument(argc, argv, 3, 64));
      } else {
        stream(200'000, 64);
        stream(20'000, 4 * 1024);
        stream(2'000, 64 * 1024);
      }
    } else if (mode == "all") {
      stream(200'000, 64);
      stream(20'000, 4 * 1024);
      stream(2'000, 64 * 1024);
    }
    if (mode == "replay" || mode == "all") {
      if (custom) {
        replay(argument(argc, argv, 2, 0), argument(argc, argv, 3, 256));
      } else {
        // Replays stay below the early-update limit of 65,536 updates and 64 MiB per open.
        replay(8'000, 256);
        replay(600, 16 * 1024);
      }
    }
    if (mode == "deadline" || mode == "all") {
      if (custom) {
        deadline(argument(argc, argv, 2, 0), argument(argc, argv, 3, 64));
      } else {
        deadline(200'000, 64);
        deadline(10'000, 16 * 1024);
      }
    }
    if (mode == "shutdown" || mode == "all") {
      for (const auto behavior : {"eof", "term", "stubborn"}) shutdown(behavior);
    }
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
