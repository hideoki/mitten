#include <sys/resource.h>
#if defined(__APPLE__)
#include <mach/mach.h>
#else
#include <unistd.h>
#endif

#include <algorithm>
#include <charconv>
#include <chrono>
#include <format>
#include <fstream>
#include <glaze/base64/base64.hpp>
#include <iostream>
#include <stdexcept>

#include "session_manager.hpp"
#include "tui_transcript.hpp"

namespace {

using namespace mitten;
using namespace mitten::acp_v1;
using Clock = std::chrono::steady_clock;

constexpr std::size_t REPLY_CHUNKS = 8;
constexpr std::size_t TOOL_EVERY = 16;
constexpr std::size_t TOOL_CHUNKS = 12;
constexpr std::size_t TOOL_CHUNK_BYTES = 32 * 1024;
constexpr std::size_t TERMINAL_TAIL_BYTES = 256 * 1024;
constexpr std::size_t COMPACT_EVERY = 8;
constexpr std::string_view PROMPT = "Check the build";
constexpr std::string_view SUMMARY = "Earlier checks completed. Retain test results for the next turn.";
constexpr std::string_view RUNNING = R"({"sessionUpdate":"state_update","state":"running","background":[]})";
constexpr std::string_view IDLE = R"({"sessionUpdate":"state_update","state":"idle","background":[]})";

void require(bool condition, std::string_view message) {
  if (!condition) throw std::runtime_error(std::string(message));
}

struct Samples {
  void add(Clock::time_point start) {
    values.push_back(std::chrono::duration<double, std::micro>(Clock::now() - start).count());
  }

  void print(std::string_view name, std::optional<std::size_t> history = {}) {
    if (values.empty()) return;
    std::ranges::sort(values);
    const auto percentile = [&](std::size_t p) { return values[(values.size() * p + 99) / 100 - 1]; };
    const auto size = history ? std::format(" history={}", *history) : std::string{};
    std::cout << std::format("time {}{} samples={} p50_us={:.3f} p95_us={:.3f} max_us={:.3f}\n", name, size,
                             values.size(), percentile(50), percentile(95), values.back());
  }

  std::vector<double> values;
};

double mib(std::size_t bytes) { return static_cast<double>(bytes) / (1024 * 1024); }

std::size_t resident_bytes() {
#if defined(__APPLE__)
  mach_task_basic_info_data_t info{};
  mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
  require(
      task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info), &count) == KERN_SUCCESS,
      "Could not read process RSS.");
  return info.resident_size;
#else
  std::ifstream statm("/proc/self/statm");
  std::size_t pages, resident;
  require(static_cast<bool>(statm >> pages >> resident), "Could not read /proc/self/statm.");
  const auto page_size = sysconf(_SC_PAGESIZE);
  require(page_size > 0, "Could not read system page size.");
  return resident * static_cast<std::size_t>(page_size);
#endif
}

std::size_t peak_resident_bytes() {
  rusage stats{};
  require(getrusage(RUSAGE_SELF, &stats) == 0, "Could not read peak process RSS.");
#if defined(__APPLE__)
  return stats.ru_maxrss;
#else
  return stats.ru_maxrss * 1024;
#endif
}

struct Retained {
  void add(const TranscriptContent& transcript) {
    entries += transcript.entries().size();
    for (const auto& entry : transcript.entries()) {
      if (const auto* message = std::get_if<Message>(&entry)) {
        message_bytes += message->text.size();
      } else if (const auto* tool = std::get_if<ToolCall>(&entry)) {
        if (tool->terminal_output) terminal_bytes += tool->terminal_output->size();
        if (tool->content) {
          for (const auto& block : *tool->content) {
            if (block.content && block.content->text) tool_text_bytes += block.content->text->size();
          }
        }
      } else if (const auto* compaction = std::get_if<Compaction>(&entry)) {
        ++compactions;
        if (compaction->summary) {
          for (const auto& text : *compaction->summary) summary_bytes += text.size();
        }
      }
    }
  }

  void print(std::string_view model) const {
    std::cout << std::format(
        "retained model={} entries={} message_bytes={} tool_text_bytes={} terminal_bytes={} compactions={} "
        "summary_bytes={}\n",
        model, entries, message_bytes, tool_text_bytes, terminal_bytes, compactions, summary_bytes);
  }

  bool operator==(const Retained&) const = default;

  std::size_t entries = 0;
  std::size_t message_bytes = 0;
  std::size_t tool_text_bytes = 0;
  std::size_t terminal_bytes = 0;
  std::size_t compactions = 0;
  std::size_t summary_bytes = 0;
};

class Buffer {
public:
  Buffer(SessionHandle handle, bool with_view)
      : connection_(
            [this](std::string message) {
              request_ = std::move(message);
              return true;
            },
            true),
        session(connection_, "/benchmark", {}, {}, {}, handle),
        target{handle, 1},
        id(std::format("session-{}", handle)) {
    session.start();
    reply(R"({"protocolVersion":2,"info":{"name":"benchmark","version":"1"},"capabilities":{"session":{}}})");
    reply(std::format(R"({{"sessionId":"{}"}})", id));
    require(session.protocol_version() == 2 && session.state() == Session::State::Ready, "ACP v2 setup failed.");
    if (with_view) view.emplace();
  }

  void update(std::string_view data) { session.apply_update({id, rpc::Raw{data}}); }

  std::shared_ptr<const SessionSnapshot> snapshot(std::uint64_t revision) const {
    return std::make_shared<SessionSnapshot>(target, revision, session, false, false, false);
  }

  void drain_events() {
    auto events = session.take_events();
    if (view) {
      for (auto& event : events) view->add(std::move(event));
    }
  }

  void draw(int width, bool working) {
    ftxui::Screen screen(width, 32);
    ftxui::Render(screen, view->render(width, 32, working));
  }

private:
  void reply(std::string_view result) {
    const auto request = rpc::parse(request_);
    require(request && request->id, "Fixture did not receive an ACP request.");
    const auto response = glz::write_json(rpc::Response<rpc::Raw>{.id = *request->id, .result = rpc::Raw{result}});
    require(response.has_value(), "Could not encode fixture response.");
    session.receive(*response);
  }

  std::string request_;
  AgentConnection connection_;

public:
  Session session;
  const SessionTarget target;
  const std::string id;
  std::optional<tui::Transcript> view;
};

std::string lines(std::size_t size, std::string_view line) {
  std::string text;
  while (text.size() < size) text += line;
  text.resize(size);
  return text;
}

std::string quote(std::string_view text) {
  auto result = glz::write_json(text);
  require(result.has_value(), "Could not encode benchmark payload.");
  return std::move(*result);
}

void tool_update(Buffer& buffer, std::string_view id, std::string_view status) {
  buffer.update(std::format(
      R"({{"sessionUpdate":"tool_call_update","toolCallId":"{}","title":"Check build","kind":"execute","status":"{}","capabilities":{{"cancel":{{}}}}}})",
      id, status));
}

void compact(Buffer& buffer, std::string_view id) {
  buffer.update(
      std::format(R"({{"sessionUpdate":"compaction_update","compactionId":"{}","status":"in_progress"}})", id));
  buffer.update(std::format(
      R"({{"sessionUpdate":"compaction_summary_chunk","compactionId":"{}","content":{{"type":"text","text":"{}"}}}})",
      id, SUMMARY));
  buffer.update(std::format(R"({{"sessionUpdate":"compaction_update","compactionId":"{}","status":"completed"}})", id));
}

void memory_checkpoint(std::size_t turn) {
  const auto resident = resident_bytes();
  std::cout << std::format("memory turns_per_session={} rss_MiB={:.2f} peak_rss_MiB={:.2f}\n", turn, mib(resident),
                           mib(peak_resident_bytes()));
}

void workload(std::size_t turns, std::size_t sessions, bool with_view) {
  std::vector<std::unique_ptr<Buffer>> buffers;
  for (std::size_t i = 0; i < sessions; ++i) {
    buffers.push_back(std::make_unique<Buffer>(i + 1, with_view));
    buffers.back()->drain_events();
    if (with_view) buffers.back()->draw(100, false);
  }

  const std::string reply_text = lines(768, "The build is progressing. Review the latest test results.\n");
  const std::string reply_payload = quote(reply_text);
  const std::string tool_text = quote(lines(TOOL_CHUNK_BYTES, "Compilation completed with zero warnings.\n"));
  const std::string terminal_data = glz::write_base64(lines(TOOL_CHUNK_BYTES, "Running build target...done.\n"));
  Samples snapshot, streaming_frame, completion_frame, resize_frame, structured_detail, terminal_detail;
  std::uint64_t revision = 0;
  std::size_t tail_rows = 0;

  const auto publish = [&](Buffer& active, Samples& frames, bool working) {
    for (auto& buffer : buffers) {
      const auto started = Clock::now();
      const auto current = buffer->snapshot(++revision);
      snapshot.add(started);
      require(current->can_submit(), "Unexpected session state while publishing.");
      buffer->drain_events();
    }
    if (active.view) {
      const auto started = Clock::now();
      active.draw(100, working);
      frames.add(started);
    }
  };

  std::cout << std::format("workload turns_per_session={} sessions={} mode={}\n", turns, sessions,
                           with_view ? "with-view" : "session-only");
  memory_checkpoint(0);
  for (std::size_t index = 0; index < turns; ++index) {
    const auto turn = index + 1;
    const bool burst = turn % TOOL_EVERY == 0;
    const auto turn_id = std::to_string(turn);
    const auto tool_id = "tool-" + turn_id;
    auto& active = *buffers[index % buffers.size()];
    for (auto& buffer : buffers) {
      buffer->update(RUNNING);
      buffer->update(std::format(
          R"({{"sessionUpdate":"user_message","messageId":"user-{}","content":[{{"type":"text","text":"{}"}}]}})",
          turn_id, PROMPT));
      tool_update(*buffer, tool_id, "in_progress");
      if (burst) {
        buffer->update(std::format(
            R"({{"sessionUpdate":"terminal_update","terminalId":"{}","command":"cmake --build"}})", tool_id));
      }
    }

    const auto reply_chunk = std::format(
        R"({{"sessionUpdate":"agent_message_chunk","messageId":"reply-{}","content":{{"type":"text","text":{}}}}})",
        turn_id, reply_payload);
    const auto structured_chunk =
        burst
            ? std::format(
                  R"({{"sessionUpdate":"tool_call_content_chunk","toolCallId":"{}","content":{{"type":"content","content":{{"type":"text","text":{}}}}}}})",
                  tool_id, tool_text)
            : std::string{};
    const auto terminal_chunk =
        burst ? std::format(R"({{"sessionUpdate":"terminal_output_chunk","terminalId":"{}","data":"{}"}})", tool_id,
                            terminal_data)
              : std::string{};
    for (std::size_t chunk = 0; chunk < (burst ? TOOL_CHUNKS : REPLY_CHUNKS); ++chunk) {
      for (auto& buffer : buffers) {
        if (chunk < REPLY_CHUNKS) buffer->update(reply_chunk);
        if (burst) {
          buffer->update(structured_chunk);
          buffer->update(terminal_chunk);
        }
      }
      publish(active, streaming_frame, true);
    }

    for (auto& buffer : buffers) {
      tool_update(*buffer, tool_id, "completed");
      if (burst) {
        buffer->update(std::format(
            R"({{"sessionUpdate":"terminal_update","terminalId":"{}","exitStatus":{{"exitCode":0}}}})", tool_id));
      }
      if (turn % COMPACT_EVERY == 0) compact(*buffer, "compact-" + turn_id);
      buffer->update(IDLE);
    }
    publish(active, completion_frame, false);
    if (turn == turns || turn % std::max<std::size_t>(1, turns / 4) == 0) memory_checkpoint(turn);
  }

  Retained session_payload, view_payload;
  for (auto& buffer : buffers) {
    session_payload.add(buffer->session.transcript());
    if (!buffer->view) continue;
    view_payload.add(buffer->view->content());
    for (const int width : {80, 100}) {
      const auto started = Clock::now();
      buffer->draw(width, false);
      resize_frame.add(started);
    }
    if (turns < TOOL_EVERY) continue;
    const auto last = "tool-" + std::to_string(turns / TOOL_EVERY * TOOL_EVERY);
    for (const auto kind : {ActivityKind::Tool, ActivityKind::Terminal}) {
      const auto* call = buffer->view->tool({kind, last});
      require(call, "Missing tool in transcript view.");
      const auto started = Clock::now();
      std::vector<tui::Row> rows;
      tui::describe_tool(rows, *call, 96);
      (kind == ActivityKind::Tool ? structured_detail : terminal_detail).add(started);
      tail_rows += rows.size();
    }
  }

  const auto bursts = sessions * (turns / TOOL_EVERY);
  const auto compactions = sessions * (turns / COMPACT_EVERY);
  require(session_payload == Retained{turns * sessions * 3 + bursts + compactions,
                                      turns * sessions * (PROMPT.size() + reply_text.size() * REPLY_CHUNKS),
                                      bursts * TOOL_CHUNKS * TOOL_CHUNK_BYTES, bursts * TERMINAL_TAIL_BYTES,
                                      compactions, compactions * SUMMARY.size()},
          "ACP output or transcript retention differs from the workload.");
  session_payload.print("session");
  if (with_view) {
    require(session_payload == view_payload, "The view and session payloads differ.");
    view_payload.print("view");
    std::cout << "detail_rows=" << tail_rows << '\n';
  }
  snapshot.print("workload_snapshot");
  streaming_frame.print("streaming_frame");
  completion_frame.print("completion_frame");
  resize_frame.print("resize_frame");
  structured_detail.print("structured_detail");
  terminal_detail.print("terminal_detail");
}

void scaling() {
  constexpr std::size_t LIVE = 8;
  constexpr std::size_t SAMPLES = 128;
  Buffer buffer(1, false);
  std::vector<ActivityId> live;
  for (std::size_t i = 0; i < LIVE; ++i) {
    live.push_back({ActivityKind::Tool, "live-tool-" + std::to_string(i)});
    tool_update(buffer, live.back().id, "in_progress");
  }

  std::size_t previous = 0;
  for (const std::size_t history : {0, 1000, 4000, 16000}) {
    for (auto i = previous; i < history; ++i) {
      tool_update(buffer, "completed-tool-call-" + std::to_string(i), "completed");
      buffer.drain_events();
    }
    previous = history;
    Samples snapshot, list_ids, filter;
    for (std::size_t i = 0; i < SAMPLES; ++i) {
      auto started = Clock::now();
      const auto current = buffer.snapshot(i);
      snapshot.add(started);
      require(std::ranges::all_of(live, [&](const auto& id) { return current->can_cancel_activity(id); }),
              "Snapshot lost a live activity.");
      require(!current->can_cancel_activity({ActivityKind::Tool, "completed-tool-call-0"}),
              "Snapshot marked a completed tool as cancellable.");

      started = Clock::now();
      const auto ids = buffer.session.transcript().tools();
      list_ids.add(started);
      require(ids.size() == history + LIVE, "Transcript lost tool history.");

      started = Clock::now();
      const auto count =
          std::ranges::count_if(ids, [&](const auto& id) { return buffer.session.can_cancel_activity(id); });
      filter.add(started);
      require(count == LIVE, "Unexpected number of cancellable activities.");
    }
    snapshot.print("scale_snapshot", history);
    list_ids.print("scale_list_ids", history);
    filter.print("scale_filter", history);
  }
}

std::size_t positive_integer(std::string_view value) {
  std::size_t number = 0;
  const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), number);
  require(error == std::errc{} && end == value.data() + value.size() && number > 0, "Expected a positive integer.");
  return number;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    const std::string_view mode = argc > 1 ? argv[1] : "with-view";
    if (mode == "scaling" && argc == 2) {
      scaling();
    } else if ((mode == "with-view" || mode == "session-only") && argc <= 4) {
      workload(argc > 2 ? positive_integer(argv[2]) : 512, argc > 3 ? positive_integer(argv[3]) : 4,
               mode == "with-view");
    } else {
      throw std::runtime_error("Usage: mitten_transcript_bench [with-view|session-only [turns [sessions]]] or scaling");
    }
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
