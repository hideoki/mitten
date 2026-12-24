#include "session_manager.hpp"

#include <gtest/gtest.h>
#include <signal.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

#include "stdio_transport.hpp"
#include "transcript_content.hpp"

namespace mitten {
namespace {

using namespace std::chrono_literals;
using acp::Message;
using acp::TranscriptContent;
using RestartMode = SessionManager::RestartMode;
using State = acp::SessionState;

constexpr std::string_view STARTUP = R"(
  IFS= read -r initialize || exit 2
  printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1}}'
  IFS= read -r open || exit 3
  printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"s"}}'
)";

template <class Predicate>
std::shared_ptr<const SessionSnapshot> wait_for_snapshot(const SessionManager& manager, Predicate predicate,
                                                         SessionHandle handle = 0) {
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  do {
    auto snapshot = manager.snapshot(handle);
    if (snapshot && predicate(*snapshot)) return snapshot;
    std::this_thread::sleep_for(5ms);
  } while (std::chrono::steady_clock::now() < deadline);
  return {};
}

std::vector<SessionTitleChange> take_title_changes(SessionManager& manager) {
  const auto deadline = std::chrono::steady_clock::now() + 3s;
  do {
    if (auto changes = manager.take_title_changes(); !changes.empty()) return changes;
    std::this_thread::sleep_for(5ms);
  } while (std::chrono::steady_clock::now() < deadline);
  return {};
}

struct RemovedFile {
  ~RemovedFile() {
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
  }

  std::filesystem::path path;
};

std::filesystem::path title_flag(std::string_view name) {
  auto path =
      std::filesystem::temp_directory_path() / ("mitten-" + std::string(name) + "-" + std::to_string(::getpid()));
  std::filesystem::remove(path);
  return path;
}

void read_transcript(TranscriptContent& transcript, SessionManager& manager, SessionHandle handle) {
  auto publication = manager.read(handle);
  if (publication.reset_transcript) transcript = {};
  for (auto& event : publication.events) transcript.add(std::move(event));
}

std::optional<SessionManager::DebugSnapshot> debug_snapshot(SessionManager& manager, SessionHandle handle,
                                                            std::uint64_t request) {
  const auto deadline = std::chrono::steady_clock::now() + 3s;
  bool queued = false;
  do {
    if (!queued) queued = manager.request_debug_snapshot(handle, request);
    auto snapshot = manager.take_debug_snapshot();
    if (snapshot && snapshot->request == request) return snapshot;
    std::this_thread::sleep_for(5ms);
  } while (std::chrono::steady_clock::now() < deadline);
  return {};
}

// Preset settings make every creation on this agent start with session/options.
constexpr std::string_view OPTIONS_STARTUP = R"(
  IFS= read -r initialize
  echo '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"options":{}}}}}'
  IFS= read -r first_options
  echo '{"jsonrpc":"2.0","id":2,"result":{"configOptions":[]}}'
  IFS= read -r first
  echo '{"jsonrpc":"2.0","id":3,"result":{"sessionId":"first"}}'
  IFS= read -r options
)";

AgentCommand options_command(const std::string& script) {
  return {{"/bin/sh", "-c", script}, {}, {.agent_settings = {{"model", std::string("deep")}}}};
}

TEST(SessionManager, OptionsTimeoutLeavesTheSharedSessionUsable) {
  const std::string script = std::string(OPTIONS_STARTUP) + R"(
    IFS= read -r prompt
    echo '{"jsonrpc":"2.0","id":5,"result":{"stopReason":"end_turn"}}'
    IFS= read -r done
  )";
  SessionManager manager(options_command(script), "/workspace", {}, {}, false, {.control = 250ms});
  manager.start(false);
  const auto first = wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Ready; });
  ASSERT_TRUE(first);
  const auto failed = manager.open(first->target(), "/workspace", {});
  ASSERT_TRUE(failed);
  ASSERT_TRUE(wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Failed; }, *failed));
  ASSERT_TRUE(manager.submit_prompt(first->target(), "continue").value_or(false));
  EXPECT_TRUE(wait_for_snapshot(manager, [](const auto& s) { return s.completed_turns() == 1; }));
}

TEST(SessionManager, QueuesOpensBehindAnOptionsHandshake) {
  const std::string script = std::string(OPTIONS_STARTUP) + R"(
    IFS= read -r prompt
    case "$prompt" in *session/prompt*) ;; *) exit 2 ;; esac
    echo '{"jsonrpc":"2.0","id":4,"result":{"configOptions":[{"id":"model","name":"Model","type":"select","currentValue":"fast","options":[{"name":"Deep","value":"deep"},{"name":"Fast","value":"fast"}]}]}}'
    echo '{"jsonrpc":"2.0","id":5,"result":{"stopReason":"end_turn"}}'
    IFS= read -r created
    case "$created" in *session/new*'"configId":"model"'*'"value":"deep"'*) ;; *) exit 3 ;; esac
    echo '{"jsonrpc":"2.0","id":6,"result":{"sessionId":"optioned"}}'
    IFS= read -r queued
    case "$queued" in *session/options*) ;; *) exit 4 ;; esac
    echo '{"jsonrpc":"2.0","id":7,"result":{"configOptions":[]}}'
    IFS= read -r queued_create
    case "$queued_create" in *session/new*) ;; *) exit 5 ;; esac
    echo '{"jsonrpc":"2.0","id":8,"result":{"sessionId":"queued"}}'
    IFS= read -r done
  )";
  SessionManager manager(options_command(script), "/workspace", {}, {}, false);
  manager.start(false);
  const auto first = wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Ready; });
  ASSERT_TRUE(first);
  const auto optioned = manager.open(first->target(), "/workspace", {});
  ASSERT_TRUE(optioned);
  ASSERT_TRUE(wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::LoadingOptions; }, *optioned));
  const auto queued = manager.open(first->target(), "/workspace", {});
  ASSERT_TRUE(queued);
  // The prompt is the next line the agent reads, so the queued open sent nothing before it.
  ASSERT_TRUE(manager.submit_prompt(first->target(), "release").value_or(false));
  ASSERT_TRUE(wait_for_snapshot(manager, [](const auto& s) { return s.session_id() == "optioned"; }, *optioned));
  ASSERT_TRUE(wait_for_snapshot(manager, [](const auto& s) { return s.session_id() == "queued"; }, *queued));
}

TEST(SessionManager, DiagnosesUnansweredRequestsAndDisconnectedBuffers) {
  const std::string script = std::string(STARTUP) + R"(
    IFS= read -r prompt
    IFS= read -r cancel
    exit 0
  )";
  SessionManager manager({{"/bin/sh", "-c", script}, {}}, "/workspace/private-path", {}, {}, false);
  manager.start(false);
  const auto ready = wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Ready; });
  ASSERT_TRUE(ready);
  const auto target = ready->target();
  ASSERT_TRUE(manager.submit_prompt(target, "private prompt").value_or(false));
  const auto running = debug_snapshot(manager, target.handle, 1);
  ASSERT_TRUE(running && running->active_connection);
  ASSERT_EQ(running->buffers.size(), 1u);
  EXPECT_EQ(running->buffers.front().state, State::Running);
  EXPECT_TRUE(running->active_connection->active);
  EXPECT_EQ(running->active_connection->generation, target.generation);
  ASSERT_EQ(running->active_connection->requests.count, 1u);
  EXPECT_EQ(running->active_connection->requests.oldest.front().method, "session/prompt");
  EXPECT_EQ(running->active_connection->requests.oldest.front().id, 3);

  ASSERT_TRUE(manager.cancel_turn(target));
  ASSERT_TRUE(wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Failed; }));
  const auto disconnected = debug_snapshot(manager, target.handle, 2);
  ASSERT_TRUE(disconnected && disconnected->active_connection);
  EXPECT_EQ(disconnected->buffers.front().state, State::Failed);
  EXPECT_FALSE(disconnected->active_connection->active);
  EXPECT_EQ(disconnected->active_connection->failure, SessionManager::DebugSnapshot::Failure::Transport);
  EXPECT_EQ(disconnected->active_connection->requests.count, 0u);
}

TEST(SessionManager, RetiresOnlyTheSharedGenerationWhenARequiredPermissionReplyCannotBeQueued) {
  constexpr std::string_view initialize = R"(
    IFS= read -r initialize || exit 2
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":2,"info":{"name":"fixture","version":"1"},"capabilities":{"session":{}}}}'
    IFS= read -r open || exit 3
  )";
  const std::string shared_script = std::string(initialize) + R"(
    permission() {
      printf '{"jsonrpc":"2.0","id":"%s","method":"session/request_permission","params":{"sessionId":"%s","title":"Review","options":[{"optionId":"allow","name":"Allow","kind":"allow_once"},{"optionId":"deny","name":"Deny","kind":"reject_once"}]}}\n' "$1" "$2"
    }
    permission_id=$(printf '%01024d' 0)
    case "$open" in
      *'"method":"session/resume"'*'"sessionId":"a"'*)
        printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"a","update":{"sessionUpdate":"replay_complete"}}}'
        printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"a","update":{"sessionUpdate":"state_update","state":"idle"}}}'
        printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{}}'
        permission "$permission_id" a
        IFS= read -r answer || exit 4
        case "$answer" in *'"id":"'"$permission_id"'"'*'"optionId":"deny"'*) ;; *) exit 5 ;; esac
        IFS= read -r prompt || exit 6
        case "$prompt" in *'"method":"session/prompt"'*) ;; *) exit 7 ;; esac
        printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"a","update":{"sessionUpdate":"state_update","state":"running"}}}'
        printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{"messageId":"reopened"}}'
        printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"a","update":{"sessionUpdate":"state_update","state":"idle"}}}'
        cat >/dev/null ;;
      *)
        printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"a"}}'
        IFS= read -r next || exit 8
        printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{"sessionId":"b"}}'
        permission "$permission_id" a
        permission other-permission b
        sleep 30 ;;
    esac
  )";
  const AgentCommand independent{{"/bin/sh", "-c", std::string(initialize) + R"(
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"independent"}}'
    IFS= read -r prompt || exit 4
    printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"independent","update":{"sessionUpdate":"state_update","state":"running"}}}'
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{"messageId":"independent-prompt"}}'
    printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"independent","update":{"sessionUpdate":"state_update","state":"idle"}}}'
    cat >/dev/null
  )"},
                                 {},
                                 {},
                                 "independent",
                                 ConnectionMode::PerSession};

  const auto ready = [](const auto& snapshot) { return snapshot.state() == State::Ready; };
  const auto asking = [](const auto& snapshot) { return snapshot.permission_sequence().has_value(); };
  const auto failed = [](const auto& snapshot) { return snapshot.state() == State::Failed; };
  const std::string large_prompt(StdioTransport::MAX_FRAME_BYTES - 256, 'x');
  for (const auto choice : std::array<std::optional<std::size_t>, 3>{0, 1, std::nullopt}) {
    SCOPED_TRACE(choice.value_or(2));
    SessionManager manager({{"/bin/sh", "-c", shared_script}, {}}, "/a", {}, {}, true);
    manager.start(false);
    const auto a = wait_for_snapshot(manager, ready);
    ASSERT_TRUE(a);
    const auto b = manager.open(a->target(), "/b");
    ASSERT_TRUE(b);
    const auto permission = wait_for_snapshot(manager, asking);
    const auto other_permission = wait_for_snapshot(manager, asking, *b);
    ASSERT_TRUE(permission && other_permission);
    EXPECT_EQ(other_permission->target().generation, a->target().generation);
    const auto separate = manager.restart({}, independent, RestartMode::NewSession, false);
    ASSERT_TRUE(separate);
    const auto separate_session = wait_for_snapshot(manager, ready, *separate);
    ASSERT_TRUE(separate_session);

    ASSERT_TRUE(manager.submit_prompt(a->target(), large_prompt).value_or(false));
    std::uint64_t debug_request = 0;
    const auto first_write = [&] {
      const auto deadline = std::chrono::steady_clock::now() + 3s;
      do {
        const auto debug = debug_snapshot(manager, a->target().handle, ++debug_request);
        if (debug && debug->active_connection && debug->active_connection->queues &&
            debug->active_connection->queues->send_frames == 0)
          return true;
      } while (std::chrono::steady_clock::now() < deadline);
      return false;
    };
    ASSERT_TRUE(first_write());
    // The child stopped reading. With one frame in flight, two near-limit frames leave less than one reply.
    ASSERT_TRUE(manager.submit_prompt(a->target(), large_prompt).value_or(false));
    ASSERT_TRUE(manager.submit_prompt(a->target(), large_prompt).value_or(false));
    EXPECT_FALSE(manager.submit_prompt(a->target(), std::string(1024, 'x')).value_or(true));
    ASSERT_EQ(manager.snapshot()->state(), State::Running);
    ASSERT_TRUE(manager.snapshot()->permission_sequence());

    const auto rejected = manager.choose_permission(permission->target(), *permission->permission_sequence(), choice);
    ASSERT_FALSE(rejected);
    EXPECT_TRUE(rejected.error().contains("send queue is full"));
    const auto disconnected_a = wait_for_snapshot(manager, failed);
    const auto disconnected_b = wait_for_snapshot(manager, failed, *b);
    ASSERT_TRUE(disconnected_a && disconnected_b);
    EXPECT_FALSE(disconnected_a->permission());
    EXPECT_FALSE(disconnected_b->permission());
    EXPECT_EQ(disconnected_a->unanswered_prompts().size(), 3u);
    const auto debug = debug_snapshot(manager, a->target().handle, ++debug_request);
    ASSERT_TRUE(debug && debug->active_connection);
    EXPECT_EQ(debug->connection_count, 1u);
    EXPECT_EQ(debug->active_connection->failure, SessionManager::DebugSnapshot::Failure::Transport);
    EXPECT_FALSE(debug->active_connection->active);
    EXPECT_FALSE(debug->active_connection->queues);
    EXPECT_EQ(debug->active_connection->requests.count, 0u);
    EXPECT_EQ(debug->active_connection->incoming_requests, 0u);

    EXPECT_EQ(manager.snapshot(*separate)->target(), separate_session->target());
    EXPECT_EQ(manager.snapshot(*separate)->state(), State::Ready);
    EXPECT_TRUE(manager.submit_prompt(separate_session->target(), "Independent prompt").value_or(false));
    ASSERT_TRUE(wait_for_snapshot(manager, ready, *separate));

    ASSERT_TRUE(manager.reopen(disconnected_a->target()));
    const auto reopened = wait_for_snapshot(manager, asking);
    ASSERT_TRUE(reopened);
    EXPECT_EQ(reopened->session_id(), "a");
    EXPECT_NE(reopened->target().generation, permission->target().generation);
    EXPECT_EQ(manager.snapshot(*b)->state(), State::Failed);
    const auto stale = manager.choose_permission(permission->target(), *permission->permission_sequence(), 0);
    ASSERT_FALSE(stale);
    EXPECT_EQ(stale.error(), "The session connection changed.");
    ASSERT_TRUE(manager.choose_permission(reopened->target(), *reopened->permission_sequence(), 1));
    ASSERT_TRUE(manager.submit_prompt(reopened->target(), "After reconnect").value_or(false));
    ASSERT_TRUE(wait_for_snapshot(manager, ready));
  }
}

TEST(SessionManager, ReportsMissingConnectionAndRejectsRequestsAfterShutdown) {
  SessionManager manager({{"/bin/false"}, {}}, "/workspace", {}, {}, false);
  const auto snapshot = debug_snapshot(manager, 0, 1);
  ASSERT_TRUE(snapshot);
  EXPECT_EQ(snapshot->buffer_count, 1u);
  EXPECT_FALSE(snapshot->active_connection);
  manager.shutdown();
  EXPECT_FALSE(manager.request_debug_snapshot(0, 2));
  EXPECT_FALSE(manager.take_debug_snapshot());
}

TEST(SessionManager, TimesOutInitializationAndSessionLoad) {
  for (const bool hang_on_load : {false, true}) {
    const std::string script = hang_on_load ? R"(
      IFS= read -r initialize
      printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"loadSession":true}}}'
      IFS= read -r load
      cat >/dev/null
    )"
                                            : "cat >/dev/null";
    SessionManager manager({{"/bin/sh", "-c", script}, {}}, "/workspace", hang_on_load ? "saved" : "", {}, false,
                           {.control = hang_on_load ? 1s : 80ms, .session_setup = 80ms});
    manager.start(false);
    const auto failed = wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Failed; });
    ASSERT_TRUE(failed);
    const std::string_view method = hang_on_load ? "session/load" : "initialize";
    const auto events = manager.read().events;
    EXPECT_TRUE(std::ranges::any_of(events, [&](const auto& event) {
      const auto* message = std::get_if<Message>(&event);
      return message && message->text.contains("No response to " + std::string(method));
    }));
  }
}

TEST(SessionManager, TimesOutCloseAndKeepsTheDisconnectedBuffer) {
  const std::string script = R"(
    IFS= read -r initialize
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"close":{}}}}}'
    IFS= read -r open
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"s"}}'
    IFS= read -r close
    cat >/dev/null
  )";
  SessionManager manager({{"/bin/sh", "-c", script}, {}}, "/workspace", {}, {}, false, {.control = 350ms});
  manager.start(false);
  const auto ready = wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Ready; });
  ASSERT_TRUE(ready);
  ASSERT_TRUE(manager.close(ready->target()));
  const auto failed = wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Failed; });
  ASSERT_TRUE(failed);
  EXPECT_EQ(failed->session_id(), "s");
  const auto events = manager.read().events;
  EXPECT_TRUE(std::ranges::any_of(events, [](const auto& event) {
    const auto* message = std::get_if<Message>(&event);
    return message && message->text.contains("No response to session/close");
  }));
}

TEST(SessionManager, RetriesATimedOutListAndIgnoresItsLateResponse) {
  const std::string script = R"(
    IFS= read -r initialize
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"list":{}}}}}'
    IFS= read -r open
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"s"}}'
    IFS= read -r first_list
    IFS= read -r second_list
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{"sessions":[{"sessionId":"late","cwd":"/workspace"}]}}'
    printf '%s\n' '{"jsonrpc":"2.0","id":4,"result":{"sessions":[{"sessionId":"current","cwd":"/workspace"}]}}'
    cat >/dev/null
  )";
  SessionManager manager({{"/bin/sh", "-c", script}, {}}, "/workspace", {}, {}, false, {.control = 300ms});
  manager.start(false);
  const auto ready = wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Ready; });
  ASSERT_TRUE(ready);
  const auto query = [&] { return manager.list_sessions(ready->target(), true); };
  const auto reply = [&]() -> std::optional<acp::CatalogReply> {
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    do {
      auto update = manager.read();
      if (update.catalog_reply) return std::move(update.catalog_reply);
      std::this_thread::sleep_for(5ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return {};
  };

  const auto first = query();
  ASSERT_TRUE(first);
  const auto expired = reply();
  ASSERT_TRUE(expired);
  EXPECT_EQ(expired->query, *first);
  ASSERT_FALSE(expired->result);
  EXPECT_TRUE(expired->result.error().contains("No response to session/list"));

  const auto second = query();
  ASSERT_TRUE(second);
  const auto current = reply();
  ASSERT_TRUE(current && current->result);
  EXPECT_EQ(current->query, *second);
  ASSERT_EQ(current->result->sessions.size(), 1u);
  EXPECT_EQ(current->result->sessions.front().session_id, "current");
  EXPECT_EQ(manager.snapshot()->target(), ready->target());
}

TEST(SessionManager, ReportsStalledCancellationAndAcceptsLateCompletionInBothVersions) {
  for (const bool v2 : {false, true}) {
    const std::string script = v2 ? R"(
      IFS= read -r initialize
      printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":2,"info":{"name":"fixture","version":"1"},"capabilities":{"session":{}}}}'
      IFS= read -r open
      printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"s"}}'
      IFS= read -r prompt
      printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"s","update":{"sessionUpdate":"state_update","state":"running"}}}'
      printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{"messageId":"p"}}'
      IFS= read -r cancel
      sleep 0.5
      printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"s","update":{"sessionUpdate":"state_update","state":"idle","stopReason":"cancelled"}}}'
      cat >/dev/null
    )"
                                  : std::string(STARTUP) + R"(
      IFS= read -r prompt
      IFS= read -r cancel
      sleep 0.5
      printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{"stopReason":"cancelled"}}'
      cat >/dev/null
    )";
    SCOPED_TRACE(v2);
    SessionManager manager({{"/bin/sh", "-c", script}, {}}, "/workspace", {}, {}, v2,
                           {.control = 250ms, .cancellation = 50ms});
    manager.start(false);
    const auto ready = wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Ready; });
    ASSERT_TRUE(ready);
    ASSERT_TRUE(manager.submit_prompt(ready->target(), "Long prompt").value_or(false));
    std::this_thread::sleep_for(300ms);
    ASSERT_EQ(manager.snapshot()->state(), State::Running);
    ASSERT_TRUE(manager.cancel_turn(ready->target()));
    const auto stalled = wait_for_snapshot(manager, [](const auto& s) { return s.cancel_timed_out(); });
    ASSERT_TRUE(stalled);
    EXPECT_EQ(stalled->state(), State::Cancelling);
    const auto completed = wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Ready; });
    ASSERT_TRUE(completed);
    EXPECT_FALSE(completed->cancel_timed_out());
    EXPECT_EQ(completed->target(), ready->target());
  }
}

TEST(SessionManager, ProcessesCompletionAndQuestionWhileSubscriberIsPausedAndDrainsBeforeEof) {
  const std::string script = std::string(STARTUP) + R"(
    IFS= read -r prompt || exit 4
    printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"s","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"While paused"}}}}'
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{"stopReason":"end_turn"}}'
    printf '%s\n' '{"jsonrpc":"2.0","id":"question","method":"elicitation/create","params":{"sessionId":"s","mode":"form","message":"Confirm?","requestedSchema":{"type":"object"}}}'
    IFS= read -r answer || exit 5
    case "$answer" in *'"id":"question"'*) ;; *) exit 6 ;; esac
    printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"s","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Before EOF"}}}}'
  )";
  std::atomic<int> wakes = 0;
  SessionManager manager({{"/bin/sh", "-c", script}, {}}, "/workspace", {}, {}, false);
  manager.subscribe([&] { ++wakes; });
  manager.start(false);
  const auto ready = wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Ready; });
  ASSERT_TRUE(ready);
  manager.read();
  manager.subscribe({});
  const auto before = wakes.load();

  const auto submitted = manager.submit_prompt(ready->target(), "Input");
  ASSERT_TRUE(submitted && *submitted);
  const auto paused = wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Ready && s.form(); });
  ASSERT_TRUE(paused);
  EXPECT_EQ(paused->form()->message, "Confirm?");
  const auto question = paused->elicitation_sequence();
  ASSERT_TRUE(question);
  EXPECT_GT(paused->revision(), ready->revision());
  EXPECT_EQ(wakes.load(), before);

  manager.subscribe([&] { ++wakes; });
  EXPECT_EQ(wakes.load(), before + 1);
  const auto resumed = manager.read();
  EXPECT_EQ(resumed.snapshot->revision(), paused->revision());
  EXPECT_EQ(resumed.snapshot->elicitation_sequence(), question);
  ASSERT_EQ(resumed.events.size(), 3);
  EXPECT_EQ(std::get<Message>(resumed.events[0]).text, "Input");
  EXPECT_EQ(std::get<Message>(resumed.events[1]).text, "While paused");
  const auto id = std::get<acp::InteractionStarted>(resumed.events[2]).id;
  EXPECT_TRUE(manager.read().events.empty());

  ASSERT_TRUE(
      manager.answer_elicitation(paused->target(), *question, acp::FormAction::Accept, acp::FormValues{}));
  const auto failed = wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Failed; });
  ASSERT_TRUE(failed);
  const auto final = manager.read();
  ASSERT_EQ(final.events.size(), 3);
  EXPECT_EQ(std::get<acp::InteractionResolved>(final.events[0]).id, id);
  EXPECT_EQ(std::get<Message>(final.events[1]).text, "Before EOF");
  EXPECT_NE(std::get<Message>(final.events[2]).text.find("exit 0"), std::string::npos);
  EXPECT_EQ(final.snapshot->form(), nullptr);
}

TEST(SessionManager, StopsRoutingAReceiveBatchAfterAFatalProtocolError) {
  // One write carries a malformed response to a pending request, then a frame that would only produce a diagnostic
  // if it were decoded, then the agent exits. The frames normally reach one receive batch. If the executor happens to
  // drain between them, the regression can pass without exercising the batch path, but it never fails spuriously:
  // the connection is retired after the fatal batch either way.
  const std::string script = R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":2,"info":{"name":"fixture","version":"2"},"capabilities":{"session":{}}}}'
    IFS= read -r first
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"a"}}'
    IFS= read -r resume
    printf '%s\n%s\n' '{"jsonrpc":"2.0","id":3}' 'not json after the fatal frame'
  )";
  SessionManager manager({{"/bin/sh", "-c", script}, {}}, "/workspace", {}, {}, true);
  manager.start(false);
  const auto a = wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.state() == State::Ready; });
  ASSERT_TRUE(a);
  const auto b = manager.open(a->target(), "/workspace", acp::SessionInfo{"b", "/workspace", {}, {}});
  ASSERT_TRUE(b);
  const auto failed = [&](SessionHandle handle) {
    return wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.state() == State::Failed; }, handle);
  };
  ASSERT_TRUE(failed(a->target().handle) && failed(*b));

  for (const auto handle : {a->target().handle, *b}) {
    for (const auto& event : manager.read(handle).events) {
      const auto* message = std::get_if<Message>(&event);
      // The fatal frame reports "... JSON-RPC response."; only decoding the later frame adds "... message.".
      if (message) EXPECT_EQ(message->text.find("JSON-RPC message."), std::string::npos) << message->text;
    }
  }
  const auto debug = debug_snapshot(manager, *b, 1);
  ASSERT_TRUE(debug && debug->active_connection);
  EXPECT_FALSE(debug->active_connection->active);
  EXPECT_EQ(debug->active_connection->failure, SessionManager::DebugSnapshot::Failure::Protocol);
}

TEST(SessionManager, DetachesSubscriberAndRejectsCommandsAfterShutdown) {
  const auto script = std::string(STARTUP) + "while IFS= read -r line; do :; done";
  std::atomic<int> wakes = 0;
  SessionManager manager({{"/bin/sh", "-c", script}, {}}, "/workspace", {}, {}, false);
  manager.subscribe([&] { ++wakes; });
  manager.start(false);
  const auto ready = wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Ready; });
  ASSERT_TRUE(ready);
  EXPECT_EQ(wakes.load(), 1);
  const auto unsupported = manager.list_sessions(ready->target(), true);
  ASSERT_FALSE(unsupported);
  EXPECT_EQ(unsupported.error(), "This agent does not support listing sessions.");
  ASSERT_TRUE(manager.begin_terminal_auth(ready->target()));
  const auto transitioning = manager.list_sessions(ready->target(), true);
  ASSERT_FALSE(transitioning);
  EXPECT_EQ(transitioning.error(), "The agent connection is changing.");
  ASSERT_TRUE(manager.finish_terminal_auth(ready->target(), false));
  manager.shutdown();
  EXPECT_EQ(wakes.load(), 1);
  const auto stopped = manager.list_sessions(ready->target(), true);
  ASSERT_FALSE(stopped);
  EXPECT_EQ(stopped.error(), "The session manager is shutting down.");
}

TEST(SessionManager, RoutesConcurrentTurnsAndRequestsOnOneConnection) {
  const std::string script = R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1}}'
    IFS= read -r first
    case "$first" in *'"cwd":"/workspace"'*) ;; *) exit 2 ;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"a","configOptions":[{"id":"mode","name":"Mode","type":"boolean","currentValue":true}]}}'

    IFS= read -r prompt_a
    case "$prompt_a" in *'"sessionId":"a"'*'"text":"Prompt A"'*) ;; *) exit 3 ;; esac
    IFS= read -r second
    case "$second" in *'"cwd":"/workspace two"'*) ;; *) exit 4 ;; esac
    printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"a","update":{"sessionUpdate":"tool_call","toolCallId":"shared","title":"A activity"}}}'
    printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"b","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Early B"}}}}'
    printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"other","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Discard me"}}}}'
    printf '%s\n' '{"jsonrpc":"2.0","id":"unknown","method":"elicitation/create","params":{"sessionId":"b","mode":"form","message":"Unknown ownership","requestedSchema":{"type":"object"}}}'
    IFS= read -r rejection
    case "$rejection" in *'"id":"unknown"'*'"code":-32602'*) ;; *) exit 5 ;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":4,"method":"elicitation/create","params":{"requestId":4,"mode":"form","message":"Open B?","requestedSchema":{"type":"object"}}}'
    IFS= read -r answer
    case "$answer" in *'"id":4'*'"action":"accept"'*) ;; *) exit 6 ;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":4,"result":{"sessionId":"b","configOptions":[{"id":"mode","name":"Mode","type":"boolean","currentValue":false}]}}'

    IFS= read -r prompt_b
    case "$prompt_b" in *'"sessionId":"b"'*'"text":"Prompt B"'*) ;; *) exit 7 ;; esac
    printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"b","update":{"sessionUpdate":"tool_call","toolCallId":"shared","title":"B activity"}}}'
    printf '%s\n' '{"jsonrpc":"2.0","id":"approve-a","method":"session/request_permission","params":{"sessionId":"a","toolCall":{"toolCallId":"shared"},"options":[{"optionId":"yes","name":"Allow","kind":"allow_once"}]}}'
    IFS= read -r permission
    case "$permission" in *'"id":"approve-a"'*'"optionId":"yes"'*) ;; *) exit 8 ;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":5,"result":{"stopReason":"end_turn"}}'
    printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"a","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"A complete"}}}}'
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{"stopReason":"max_turn_requests"}}'
    while IFS= read -r line; do :; done
  )";
  SessionManager manager({{"/bin/sh", "-c", script}, {}}, "/workspace", {}, {}, false);
  manager.start(false);
  const auto a = wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.state() == State::Ready; });
  ASSERT_TRUE(a);
  ASSERT_TRUE(manager.submit_prompt(a->target(), "Prompt A").value_or(false));
  const auto b_handle = manager.open(a->target(), "/workspace two");
  ASSERT_TRUE(b_handle);
  ASSERT_NE(*b_handle, a->target().handle);
  const auto opening = wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.form(); }, *b_handle);
  ASSERT_TRUE(opening && opening->elicitation_sequence());
  EXPECT_EQ(opening->state(), State::CreatingSession);
  EXPECT_EQ(opening->form()->message, "Open B?");
  EXPECT_EQ(opening->target().generation, a->target().generation);
  EXPECT_TRUE(manager.read(*b_handle).events.empty());
  ASSERT_TRUE(manager.answer_elicitation(opening->target(), *opening->elicitation_sequence(),
                                         acp::FormAction::Accept, acp::FormValues{}));

  const auto b =
      wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.state() == State::Ready; }, *b_handle);
  ASSERT_TRUE(b);
  ASSERT_EQ(a->config_options().size(), 1u);
  EXPECT_EQ(a->config_options()[0].current, acp::ConfigValue{true});
  ASSERT_EQ(b->config_options().size(), 1u);
  EXPECT_EQ(b->config_options()[0].current, acp::ConfigValue{false});
  EXPECT_EQ(b->cwd(), "/workspace two");
  ASSERT_TRUE(manager.submit_prompt(b->target(), "Prompt B").value_or(false));

  const auto question = wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.permission(); });
  ASSERT_TRUE(question && question->permission_sequence());
  EXPECT_EQ(question->state(), State::Running);
  ASSERT_TRUE(question->permission()->tool());
  EXPECT_EQ(question->permission()->tool()->title, "A activity");
  EXPECT_EQ(manager.snapshot(*b_handle)->state(), State::Running);
  EXPECT_EQ(manager.snapshot(*b_handle)->permission(), nullptr);
  ASSERT_TRUE(manager.choose_permission(question->target(), *question->permission_sequence(), 0));
  const auto completed =
      wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.status() == "Ready · max_turn_requests"; });
  ASSERT_TRUE(completed);
  ASSERT_TRUE(
      wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.state() == State::Ready; }, *b_handle));

  TranscriptContent a_content;
  TranscriptContent b_content;
  read_transcript(a_content, manager, a->target().handle);
  read_transcript(b_content, manager, *b_handle);
  const acp::ActivityId activity{acp::ActivityKind::Tool, "shared"};
  ASSERT_TRUE(a_content.tool(activity));
  ASSERT_TRUE(b_content.tool(activity));
  EXPECT_EQ(a_content.tool(activity)->title, "A activity");
  EXPECT_EQ(b_content.tool(activity)->title, "B activity");
  ASSERT_EQ(a_content.entries().size(), 4u);
  ASSERT_EQ(b_content.entries().size(), 3u);
  const auto& approved = std::get<acp::InteractionEntry>(a_content.entries()[2]);
  ASSERT_TRUE(approved.response && approved.response->option);
  EXPECT_EQ(approved.response->option->kind, "allow_once");
  EXPECT_EQ(std::get<Message>(a_content.entries().back()).text, "A complete");
  EXPECT_EQ(std::get<Message>(b_content.entries().front()).text, "Early B");
  EXPECT_EQ(std::get<Message>(b_content.entries()[1]).text, "Prompt B");
}

TEST(SessionManager, CoalescesLoadsAndPreservesTheRunningSessionWhenLoadFails) {
  const std::string script = R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"loadSession":true}}}'
    IFS= read -r first
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"a"}}'
    IFS= read -r prompt
    IFS= read -r load
    case "$load" in *'"method":"session/load"'*'"sessionId":"b"'*) ;; *) exit 2 ;; esac
    printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"b","update":{"sessionUpdate":"user_message_chunk","content":{"type":"text","text":"Replay"}}}}'
    printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"a","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Live A"}}}}'
    printf '%s\n' '{"jsonrpc":"2.0","id":"load-scope","method":"elicitation/create","params":{"sessionId":"b","mode":"form","message":"Authorize load","requestedSchema":{"type":"object"}}}'
    IFS= read -r answer
    case "$answer" in *'"id":"load-scope"'*'"action":"accept"'*) ;; *) exit 3 ;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":4,"error":{"code":-32002,"message":"Missing history"}}'
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{"stopReason":"end_turn"}}'
    while IFS= read -r line; do :; done
  )";
  SessionManager manager({{"/bin/sh", "-c", script}, {}}, "/workspace", {}, {}, false);
  manager.start(false);
  const auto a = wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.state() == State::Ready; });
  ASSERT_TRUE(a);
  EXPECT_EQ(manager.open(a->target(), "/other", acp::SessionInfo{"a", "/other", {}, {}}), a->target().handle);
  ASSERT_TRUE(manager.submit_prompt(a->target(), "Prompt A").value_or(false));

  const acp::SessionInfo saved{"b", "/workspace other", "Saved B", {}};
  const auto b = manager.open(a->target(), saved.cwd, saved);
  ASSERT_TRUE(b);
  const auto loading = wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.form(); }, *b);
  ASSERT_TRUE(loading && loading->elicitation_sequence());
  EXPECT_EQ(loading->state(), State::LoadingSession);
  EXPECT_EQ(manager.open(a->target(), saved.cwd, saved), b);
  EXPECT_TRUE(manager.read(*b).events.empty());
  ASSERT_TRUE(manager.answer_elicitation(loading->target(), *loading->elicitation_sequence(),
                                         acp::FormAction::Accept, acp::FormValues{}));
  ASSERT_TRUE(wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.state() == State::Failed; }, *b));
  const auto rejected = manager.read(*b);
  EXPECT_TRUE(rejected.snapshot->session_id().empty());
  ASSERT_EQ(rejected.events.size(), 1u);
  EXPECT_NE(std::get<Message>(rejected.events[0]).text.find("Missing history"), std::string::npos);
  ASSERT_TRUE(wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.state() == State::Ready; }));
  const auto live = manager.read();
  EXPECT_EQ(live.snapshot->session_id(), "a");
  ASSERT_EQ(live.events.size(), 2u);
  EXPECT_EQ(std::get<Message>(live.events[1]).text, "Live A");
}

TEST(SessionManager, AbandonsOverflowingReplayWithoutAdoptingALateResponse) {
  const std::string script = R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"loadSession":true}}}'
    IFS= read -r first
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"a"}}'
    IFS= read -r load
    i=0
    while [ "$i" -lt 65537 ]; do
      printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"b","update":{}}}'
      i=$((i+1))
    done
    IFS= read -r prompt
    case "$prompt" in *'"method":"session/prompt"'*) ;; *) exit 2 ;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{}}'
    printf '%s\n' '{"jsonrpc":"2.0","id":4,"result":{"stopReason":"end_turn"}}'
    IFS= read -r next
    case "$next" in *'"method":"session/new"'*) ;; *) exit 3 ;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":5,"result":{"sessionId":"c"}}'
    while IFS= read -r line; do :; done
  )";
  SessionManager manager({{"/bin/sh", "-c", script}, {}}, "/workspace", {}, {}, false);
  manager.start(false);
  const auto a = wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.state() == State::Ready; });
  ASSERT_TRUE(a);
  const auto b = manager.open(a->target(), "/workspace", acp::SessionInfo{"b", "/workspace", {}, {}});
  ASSERT_TRUE(b);
  const auto c = manager.open(a->target(), "/workspace");
  ASSERT_TRUE(c);
  ASSERT_TRUE(wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.state() == State::Failed; }, *b));
  const auto rejected = manager.read(*b);
  EXPECT_EQ(rejected.snapshot->state(), State::Failed);
  EXPECT_TRUE(rejected.snapshot->session_id().empty());
  ASSERT_EQ(rejected.events.size(), 1u);
  EXPECT_NE(std::get<Message>(rejected.events[0]).text.find("buffer limit"), std::string::npos);
  ASSERT_TRUE(manager.close(rejected.snapshot->target()));
  EXPECT_FALSE(manager.snapshot(*b));
  ASSERT_TRUE(manager.submit_prompt(a->target(), "Release").value_or(false));
  ASSERT_TRUE(wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.state() == State::Ready; }, *c));
  EXPECT_EQ(manager.snapshot()->session_id(), "a");
  EXPECT_EQ(manager.snapshot(*c)->session_id(), "c");
}

TEST(SessionManager, SettlesLaterOpensAfterAManualReopenExceedsTheReplayLimit) {
  const std::string original = R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"loadSession":true}}}'
    IFS= read -r first
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"a"}}'
    IFS= read -r second
    printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"b","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Retained history B"}}}}'
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{"sessionId":"b"}}'
    while IFS= read -r line; do :; done
  )";
  const AgentCommand replacement{{"/bin/sh", "-c", R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"loadSession":true}}}'
    IFS= read -r load_a
    case "$load_a" in *'"method":"session/load"'*'"sessionId":"a"'*) ;; *) exit 2 ;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{}}'
    IFS= read -r load_b
    case "$load_b" in *'"method":"session/load"'*'"sessionId":"b"'*) ;; *) exit 3 ;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":"permission-b","method":"session/request_permission","params":{"sessionId":"b","toolCall":{"toolCallId":"replay-tool","title":"Replay permission"},"options":[{"optionId":"allow","name":"Allow","kind":"allow_once"}]}}'
    printf '%s\n' '{"jsonrpc":"2.0","id":"replay-b","method":"elicitation/create","params":{"requestId":3,"mode":"form","message":"Replay B?","requestedSchema":{"type":"object"}}}'
    IFS= read -r answer
    printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"b","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Discarded replay B"}}}}'
    i=0
    while [ "$i" -lt 65536 ]; do
      printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"b","update":{}}}'
      i=$((i+1))
    done
    IFS= read -r cancelled
    case "$cancelled" in *'"id":"permission-b"'*'"outcome":{"outcome":"cancelled"}'*) ;; *) exit 4 ;; esac
    IFS= read -r prompt
    case "$prompt" in *'"method":"session/prompt"'*'"sessionId":"a"'*) ;; *) exit 5 ;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{}}'
    printf '%s\n' '{"jsonrpc":"2.0","id":4,"result":{"stopReason":"end_turn"}}'
    IFS= read -r next
    case "$next" in *'"method":"session/new"'*'"cwd":"/c"'*) ;; *) exit 6 ;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{}}'
    printf '%s\n' '{"jsonrpc":"2.0","id":5,"result":{"sessionId":"c"}}'
    while IFS= read -r line; do :; done
  )"},
                                 {},
                                 {},
                                 "fixture"};
  for (bool queue_before_overflow : {true, false}) {
    SCOPED_TRACE(queue_before_overflow);
    SessionManager manager({{"/bin/sh", "-c", original}, {}, {}, "fixture"}, "/a", {}, {}, false);
    const auto ready = [](const auto& s) { return s.state() == State::Ready; };
    manager.start(false);
    const auto a = wait_for_snapshot(manager, ready);
    ASSERT_TRUE(a);
    const auto b = manager.open(a->target(), "/b");
    ASSERT_TRUE(b && wait_for_snapshot(manager, ready, *b));
    ASSERT_TRUE(manager.restart(a->target(), replacement, RestartMode::Reopen, false));
    const auto restored = wait_for_snapshot(manager, ready);
    ASSERT_TRUE(restored);
    ASSERT_TRUE(manager.reopen(manager.snapshot(*b)->target()));
    const auto asking = wait_for_snapshot(manager, [](const auto& s) { return s.form() != nullptr; }, *b);
    ASSERT_TRUE(asking && asking->elicitation_sequence());
    ASSERT_TRUE(asking->permission() && asking->permission_sequence());

    SessionHandle c{};
    const auto queue_c = [&] {
      const auto opened = manager.open(restored->target(), "/c");
      ASSERT_TRUE(opened);
      c = *opened;
      EXPECT_EQ(manager.snapshot(c)->state(), State::Starting);
    };
    if (queue_before_overflow) queue_c();
    ASSERT_TRUE(manager.answer_elicitation(asking->target(), *asking->elicitation_sequence(),
                                           acp::FormAction::Accept, acp::FormValues{}));
    const auto failed = wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Failed; }, *b);
    ASSERT_TRUE(failed);
    EXPECT_FALSE(failed->permission());
    EXPECT_FALSE(failed->permission_sequence());
    const auto stale = manager.choose_permission(failed->target(), *asking->permission_sequence(), 0);
    ASSERT_FALSE(stale);
    EXPECT_EQ(stale.error(), "This permission request is no longer pending.");

    TranscriptContent history;
    read_transcript(history, manager, *b);
    ASSERT_FALSE(history.entries().empty());
    EXPECT_EQ(std::get<Message>(history.entries().front()).text, "Retained history B");
    EXPECT_EQ(std::get<Message>(history.entries().back()).text,
              "Session updates exceeded the buffer limit before the agent confirmed the session.");
    if (queue_before_overflow) {
      ASSERT_TRUE(manager.close(failed->target()));
      EXPECT_FALSE(manager.snapshot(*b));
    }
    if (!queue_before_overflow) queue_c();
    ASSERT_NE(c, 0u);
    ASSERT_TRUE(manager.submit_prompt(restored->target(), "Release").value_or(false));
    const auto opened = wait_for_snapshot(manager, ready, c);
    ASSERT_TRUE(opened);
    EXPECT_EQ(opened->session_id(), "c");
    EXPECT_EQ(opened->target().generation, restored->target().generation);
    EXPECT_EQ(manager.snapshot()->session_id(), "a");
    if (!queue_before_overflow) {
      ASSERT_TRUE(manager.snapshot(*b));
      EXPECT_EQ(manager.snapshot(*b)->state(), State::Failed);
      ASSERT_TRUE(manager.close(failed->target()));
      EXPECT_FALSE(manager.snapshot(*b));
    }
  }
}

TEST(SessionManager, CancelsPermissionAfterRejectedStartupLoadAndReusesTheConnection) {
  const std::string script = R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"loadSession":true}}}'
    IFS= read -r load
    case "$load" in *'"method":"session/load"'*'"sessionId":"saved"'*) ;; *) exit 2 ;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":"startup-permission","method":"session/request_permission","params":{"sessionId":"saved","toolCall":{"toolCallId":"startup-tool","title":"Replay permission"},"options":[{"optionId":"allow","name":"Allow","kind":"allow_once"}]}}'
    printf '%s\n' '{"jsonrpc":"2.0","id":"confirm-rejection","method":"elicitation/create","params":{"requestId":2,"mode":"form","message":"Release load reply?","requestedSchema":{"type":"object"}}}'
    IFS= read -r answer
    case "$answer" in *'"id":"confirm-rejection"'*'"action":"accept"'*) ;; *) exit 3 ;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"error":{"code":-32603,"message":"Startup load rejected"}}'
    IFS= read -r cancelled
    case "$cancelled" in *'"id":"startup-permission"'*'"outcome":{"outcome":"cancelled"}'*) ;; *) exit 4 ;; esac
    IFS= read -r next
    case "$next" in *'"method":"session/new"'*'"cwd":"/next"'*) ;; *) exit 5 ;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{"sessionId":"next"}}'
    while IFS= read -r line; do :; done
  )";
  SessionManager manager({{"/bin/sh", "-c", script}, {}}, "/workspace", "saved", {}, false);
  manager.start(false);
  const auto opening = wait_for_snapshot(manager, [](const auto& s) { return s.form() && s.permission(); });
  ASSERT_TRUE(opening && opening->elicitation_sequence() && opening->permission_sequence());
  ASSERT_EQ(opening->state(), State::LoadingSession);
  ASSERT_TRUE(manager.answer_elicitation(opening->target(), *opening->elicitation_sequence(),
                                         acp::FormAction::Accept, acp::FormValues{}));
  const auto failed = wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Failed; });
  ASSERT_TRUE(failed);
  EXPECT_FALSE(failed->permission());
  const auto stale = manager.choose_permission(failed->target(), *opening->permission_sequence(), 0);
  ASSERT_FALSE(stale);
  EXPECT_EQ(stale.error(), "This permission request is no longer pending.");
  ASSERT_TRUE(manager.close(failed->target()));
  EXPECT_TRUE(manager.read_all().empty());

  const auto next = manager.open({}, "/next");
  ASSERT_TRUE(next);
  const auto opened = wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Ready; }, *next);
  ASSERT_TRUE(opened);
  EXPECT_EQ(opened->target().generation, opening->target().generation);
  EXPECT_EQ(opened->session_id(), "next");
}

TEST(SessionManager, ClosingAnAuthenticationRequiredOpenReleasesTheSharedHandshake) {
  const std::string script = R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"authMethods":[{"id":"login","name":"Login"}]}}'
    IFS= read -r first
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"error":{"code":-32000,"message":"Sign in first"}}'
    IFS= read -r next
    case "$next" in *'"method":"session/new"'*'"cwd":"/next"'*) ;; *) exit 2 ;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{"sessionId":"next"}}'
    while IFS= read -r line; do :; done
  )";
  for (bool queued : {false, true}) {
    SCOPED_TRACE(queued);
    SessionManager manager({{"/bin/sh", "-c", script}, {}}, "/workspace", {}, {}, false);
    manager.start(false);
    const auto first =
        wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::AuthenticationRequired; });
    ASSERT_TRUE(first);
    std::expected<SessionHandle, std::string> next;
    if (queued) {
      next = manager.open(first->target(), "/next");
      ASSERT_TRUE(next);
      EXPECT_EQ(manager.snapshot(*next)->state(), State::Starting);
    }
    ASSERT_TRUE(manager.close(first->target()));
    EXPECT_FALSE(manager.snapshot(first->target().handle));
    if (!queued) {
      EXPECT_TRUE(manager.read_all().empty());
      next = manager.open({}, "/next");
      ASSERT_TRUE(next);
    }
    const auto opened = wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Ready; }, *next);
    ASSERT_TRUE(opened);
    EXPECT_EQ(opened->target().generation, first->target().generation);
    EXPECT_EQ(opened->session_id(), "next");
  }
}

TEST(SessionManager, FailedInitializationFailsQueuedOpensAndAllowsAnotherChild) {
  const std::string script = R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":"init-question","method":"elicitation/create","params":{"requestId":1,"mode":"form","message":"Initialize?","requestedSchema":{"type":"object"}}}'
    IFS= read -r answer
    case "$answer" in
      *'"action":"decline"'*) printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":99}}' ;;
      *'"action":"accept"'*)
        printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1}}'
        IFS= read -r open
        printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"fresh"}}' ;;
      *) exit 2 ;;
    esac
    while IFS= read -r line; do :; done
  )";
  SessionManager manager({{"/bin/sh", "-c", script}, {}}, "/workspace", {}, {}, false);
  manager.start(false);
  const auto asking = [](const auto& s) { return s.form() != nullptr; };
  const auto failed = [](const auto& s) { return s.state() == State::Failed; };
  const auto first = wait_for_snapshot(manager, asking);
  ASSERT_TRUE(first && first->elicitation_sequence());
  const auto queued = manager.open(first->target(), "/queued");
  ASSERT_TRUE(queued);
  EXPECT_EQ(manager.snapshot(*queued)->target().generation, first->target().generation);
  ASSERT_TRUE(manager.answer_elicitation(first->target(), *first->elicitation_sequence(), acp::FormAction::Decline,
                                         acp::FormValues{}));
  for (const auto handle : {first->target().handle, *queued}) {
    ASSERT_TRUE(wait_for_snapshot(manager, failed, handle));
    const auto publication = manager.read(handle);
    ASSERT_FALSE(publication.events.empty());
    EXPECT_TRUE(manager.close(publication.snapshot->target()));
  }
  const auto next = manager.open({}, "/next");
  ASSERT_TRUE(next);
  const auto fresh = wait_for_snapshot(manager, asking, *next);
  ASSERT_TRUE(fresh && fresh->elicitation_sequence());
  EXPECT_NE(fresh->target().generation, first->target().generation);
  ASSERT_TRUE(manager.answer_elicitation(fresh->target(), *fresh->elicitation_sequence(), acp::FormAction::Accept,
                                         acp::FormValues{}));
  ASSERT_TRUE(wait_for_snapshot(manager, [](const auto& s) { return s.session_id() == "fresh"; }, *next));
}

TEST(SessionManager, ReservesDedicatedLoadsThroughInitializationAuthenticationAndReplay) {
  const std::string script = R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":"init-question","method":"elicitation/create","params":{"requestId":1,"mode":"form","message":"Initialize?","requestedSchema":{"type":"object"}}}'
    IFS= read -r answer
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"loadSession":true},"authMethods":[{"id":"login","name":"Login"}]}}'
    IFS= read -r load
    case "$load" in *'"method":"session/load"'*'"sessionId":"saved"'*'"cwd":"/saved"'*) ;; *) exit 2 ;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"error":{"code":-32000,"message":"Sign in first"}}'
    IFS= read -r auth
    case "$auth" in *'"method":"authenticate"'*) ;; *) exit 3 ;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{}}'
    IFS= read -r retry
    case "$retry" in *'"method":"session/load"'*'"sessionId":"saved"'*) ;; *) exit 4 ;; esac
    printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"saved","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Saved history"}}}}'
    printf '%s\n' '{"jsonrpc":"2.0","id":"replay-question","method":"elicitation/create","params":{"requestId":4,"mode":"form","message":"Load?","requestedSchema":{"type":"object"}}}'
    IFS= read -r answer
    case "$answer" in
      *'"id":"replay-question"'*'"action":"decline"'*) printf '%s\n' '{"jsonrpc":"2.0","id":4,"error":{"code":-32603,"message":"Load rejected"}}' ;;
      *'"id":"replay-question"'*'"action":"accept"'*) printf '%s\n' '{"jsonrpc":"2.0","id":4,"result":{}}' ;;
      *) exit 5 ;;
    esac
    while IFS= read -r extra; do exit 6; done
  )";
  const AgentCommand command{{"/bin/sh", "-c", script}, {}, {}, "fixture", ConnectionMode::PerSession};
  const acp::SessionInfo saved{"saved", "/saved", {}, {}};
  SessionManager manager(command, saved.cwd, saved.session_id, {}, false);
  manager.start(false);
  const auto asking = [](const auto& s) { return s.form() != nullptr; };
  const auto initial = wait_for_snapshot(manager, asking);
  ASSERT_TRUE(initial);
  const auto open_saved = [&] { return manager.open({}, saved.cwd, saved); };
  SessionHandle handle = initial->target().handle;
  for (bool retry : {false, true}) {
    SCOPED_TRACE(retry);
    if (retry) {
      const auto next = open_saved();
      ASSERT_TRUE(next);
      EXPECT_NE(*next, handle);
      handle = *next;
    }
    const auto starting = wait_for_snapshot(manager, asking, handle);
    ASSERT_TRUE(starting && starting->elicitation_sequence());
    EXPECT_EQ(open_saved(), handle);
    ASSERT_TRUE(manager.answer_elicitation(starting->target(), *starting->elicitation_sequence(),
                                           acp::FormAction::Accept, acp::FormValues{}));
    const auto auth =
        wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::AuthenticationRequired; }, handle);
    ASSERT_TRUE(auth);
    EXPECT_EQ(open_saved(), handle);
    ASSERT_TRUE(manager.authenticate(auth->target(), "login"));
    const auto loading = wait_for_snapshot(manager, asking, handle);
    ASSERT_TRUE(loading && loading->elicitation_sequence());
    EXPECT_EQ(loading->form()->message, "Load?");
    EXPECT_EQ(open_saved(), handle);
    ASSERT_TRUE(manager.answer_elicitation(loading->target(), *loading->elicitation_sequence(),
                                           retry ? acp::FormAction::Accept : acp::FormAction::Decline,
                                           acp::FormValues{}));
    const auto final = wait_for_snapshot(
        manager, [retry](const auto& s) { return s.state() == (retry ? State::Ready : State::Failed); }, handle);
    ASSERT_TRUE(final);
    if (retry) {
      EXPECT_EQ(final->session_id(), saved.session_id);
      EXPECT_EQ(open_saved(), handle);
    }
  }
  EXPECT_EQ(manager.read_all().size(), 2u);
}

TEST(SessionManager, OpensV1ResumeWithoutReplay) {
  const std::string script = R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"resume":{}}}}}'
    IFS= read -r first
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"a"}}'
    IFS= read -r resume
    case "$resume" in *'"method":"session/resume"'*'"sessionId":"b"'*'"cwd":"/workspace other"'*) ;; *) exit 2 ;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{}}'
    while IFS= read -r line; do :; done
  )";
  SessionManager manager({{"/bin/sh", "-c", script}, {}}, "/workspace", {}, {}, false);
  manager.start(false);
  const auto a = wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.state() == State::Ready; });
  ASSERT_TRUE(a);
  const acp::SessionInfo saved{"b", "/workspace other", "Saved B", {}};
  const auto b = manager.open(a->target(), saved.cwd, saved);
  ASSERT_TRUE(b);
  ASSERT_TRUE(wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.state() == State::Ready; }, *b));
  const auto resumed = manager.read(*b);
  EXPECT_EQ(resumed.snapshot->session_id(), "b");
  EXPECT_EQ(resumed.snapshot->cwd(), saved.cwd);
  EXPECT_EQ(resumed.snapshot->session_metadata().title, saved.title);
  EXPECT_TRUE(resumed.events.empty());
}

TEST(SessionManager, OpensV2ReplayWithItsRunningForegroundAndRoutesAQuestion) {
  const std::string script = R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":2,"info":{"name":"fixture","version":"2"},"capabilities":{"session":{}}}}'
    IFS= read -r first
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"a"}}'
    IFS= read -r resume
    case "$resume" in *'"method":"session/resume"'*'"replayFrom":{"type":"start"}'*) ;; *) exit 2 ;; esac
    printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"b","update":{"sessionUpdate":"agent_message_chunk","messageId":"old","content":{"type":"text","text":"History B"}}}}'
    printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"b","update":{"sessionUpdate":"replay_complete"}}}'
    printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"b","update":{"sessionUpdate":"state_update","state":"running"}}}'
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{}}'
    printf '%s\n' '{"jsonrpc":"2.0","id":"v2-b","method":"elicitation/create","params":{"sessionId":"b","mode":"form","message":"Continue?","requestedSchema":{"type":"object"}}}'
    IFS= read -r answer
    case "$answer" in *'"id":"v2-b"'*'"action":"accept"'*) ;; *) exit 3 ;; esac
    printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"b","update":{"sessionUpdate":"state_update","state":"idle"}}}'
    while IFS= read -r line; do :; done
  )";
  SessionManager manager({{"/bin/sh", "-c", script}, {}}, "/workspace", {}, {}, true);
  manager.start(false);
  const auto a = wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.state() == State::Ready; });
  ASSERT_TRUE(a);
  const auto b = manager.open(a->target(), "/workspace", acp::SessionInfo{"b", "/workspace", {}, {}});
  ASSERT_TRUE(b);
  const auto live = wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.form(); }, *b);
  ASSERT_TRUE(live && live->elicitation_sequence());
  EXPECT_EQ(live->state(), State::Running);
  EXPECT_EQ(live->form()->message, "Continue?");
  EXPECT_EQ(manager.snapshot()->state(), State::Ready);
  EXPECT_EQ(manager.snapshot()->form(), nullptr);
  const auto resumed = manager.read(*b);
  ASSERT_EQ(resumed.events.size(), 2u);
  EXPECT_EQ(std::get<Message>(resumed.events[0]).text, "History B");
  EXPECT_EQ(std::get<std::string>(std::get<acp::InteractionStarted>(resumed.events[1]).context), "Continue?");
  ASSERT_TRUE(manager.answer_elicitation(live->target(), *live->elicitation_sequence(), acp::FormAction::Accept,
                                         acp::FormValues{}));
  ASSERT_TRUE(wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.state() == State::Ready; }, *b));
}

TEST(SessionManager, IdleSubmissionChecksTheLiveSessionOnTheExecutor) {
  const std::string script = R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":2,"info":{"name":"fixture","version":"2"},"capabilities":{"session":{}}}}'
    IFS= read -r first
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"a"}}'
    printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"a","update":{"sessionUpdate":"state_update","state":"running"}}}'
    IFS= read -r manual
    case "$manual" in *'"method":"session/prompt"'*'"text":"Manual"'*) ;; *) exit 2 ;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{"messageId":"manual"}}'
    printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"a","update":{"sessionUpdate":"state_update","state":"idle"}}}'
    printf '%s\n' '{"jsonrpc":"2.0","id":"question","method":"elicitation/create","params":{"sessionId":"a","mode":"form","message":"Continue?","requestedSchema":{"type":"object"}}}'
    IFS= read -r answer
    case "$answer" in *'"id":"question"'*) ;; *) exit 3 ;; esac
    IFS= read -r scheduled
    case "$scheduled" in *'"method":"session/prompt"'*'"text":"Scheduled"'*) ;; *) exit 4 ;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":4,"result":{"messageId":"scheduled"}}'
    while IFS= read -r line; do :; done
  )";
  SessionManager manager({{"/bin/sh", "-c", script}, {}}, "/workspace", {}, {}, true);
  manager.start(false);
  const auto opened = wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.session_id() == "a"; });
  ASSERT_TRUE(opened);
  // The target comes from an earlier snapshot, while the live session has started a turn.
  const auto target = opened->target();
  ASSERT_TRUE(wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.state() == State::Running; }));
  const auto idle = [] { return IdleSubmission{"a"}; };
  EXPECT_EQ(manager.submit_prompt(target, "Scheduled", {}, idle()).error(), "the agent is busy");
  // Ordinary submission keeps the ACP v2 follow-up semantics.
  ASSERT_TRUE(manager.submit_prompt(target, "Manual").value_or(false));

  const auto waiting = wait_for_snapshot(
      manager, [](const auto& snapshot) { return snapshot.state() == State::Ready && snapshot.form(); });
  ASSERT_TRUE(waiting && waiting->elicitation_sequence());
  EXPECT_EQ(manager.submit_prompt(target, "Scheduled", {}, idle()).error(), "the session is waiting for your response");
  EXPECT_EQ(manager.submit_prompt(target, "Scheduled", {}, IdleSubmission{"replaced"}).error(),
            "this buffer now shows a different conversation");
  ASSERT_TRUE(manager.answer_elicitation(target, *waiting->elicitation_sequence(), acp::FormAction::Accept,
                                         acp::FormValues{}));
  ASSERT_TRUE(wait_for_snapshot(manager, [](const auto& snapshot) { return !snapshot.form(); }));
  EXPECT_TRUE(manager.submit_prompt(target, "Scheduled", {}, idle()).value_or(false));
  EXPECT_TRUE(
      wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.unanswered_prompts().empty(); }));
}

TEST(SessionManager, AppliesRemoteCloseSuccessAbsenceAndFailureWithoutDeletingHistory) {
  const std::string script = R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"close":{},"delete":{}}}}}'
    IFS= read -r first
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"a"}}'
    IFS= read -r second
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{"sessionId":"b"}}'
    IFS= read -r third
    printf '%s\n' '{"jsonrpc":"2.0","id":4,"result":{"sessionId":"c"}}'
    IFS= read -r a
    case "$a" in *'"method":"session/close"'*'"sessionId":"a"'*) ;; *) exit 2;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":5,"result":{}}'
    IFS= read -r b
    case "$b" in *'"method":"session/close"'*'"sessionId":"b"'*) ;; *) exit 3;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":6,"error":{"code":-32002,"message":"Already absent"}}'
    IFS= read -r c
    case "$c" in *'"method":"session/close"'*'"sessionId":"c"'*) ;; *) exit 4;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":7,"error":{"code":-32010,"message":"Close refused"}}'
    while IFS= read -r line; do :; done
  )";
  SessionManager manager({{"/bin/sh", "-c", script}, {}}, "/workspace", {}, {}, false);
  manager.start(false);
  const auto ready = [](const SessionSnapshot& s) { return s.state() == State::Ready; };
  const auto a = wait_for_snapshot(manager, ready);
  ASSERT_TRUE(a);
  const auto b_handle = manager.open(a->target(), "/workspace/b");
  const auto c_handle = manager.open(a->target(), "/workspace/c");
  ASSERT_TRUE(b_handle && c_handle);
  const auto b = wait_for_snapshot(manager, ready, *b_handle);
  const auto c = wait_for_snapshot(manager, ready, *c_handle);
  ASSERT_TRUE(b && c);
  EXPECT_FALSE(manager.delete_history(a->target(), "b"));

  EXPECT_TRUE(manager.close(a->target()));
  EXPECT_TRUE(manager.close(b->target()));
  EXPECT_TRUE(manager.close(c->target()));
  const auto failed_close = wait_for_snapshot(
      manager, [&](const auto& s) { return s.revision() > c->revision() && s.state() == State::Ready; }, *c_handle);
  ASSERT_TRUE(failed_close);
  EXPECT_FALSE(manager.snapshot(a->target().handle));
  EXPECT_FALSE(manager.snapshot(*b_handle));
  EXPECT_EQ(failed_close->session_id(), "c");
  const auto events = manager.read(*c_handle).events;
  ASSERT_EQ(events.size(), 1u);
  EXPECT_NE(std::get<Message>(events[0]).text.find("Close refused"), std::string::npos);
}

TEST(SessionManager, AppliesAConfirmedTitleToTheMatchingBufferAndKeepsTitleTimeoutsLocal) {
  const std::string script = R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"title":{}}}}}'
    IFS= read -r first
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"a"}}'
    IFS= read -r second
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{"sessionId":"b"}}'
    IFS= read -r rename
    case "$rename" in *'"method":"session/set_title"'*'"sessionId":"b","title":"New B"'*) ;; *) exit 2;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":4,"result":{"title":"Normalized B"}}'
    IFS= read -r unanswered
    cat >/dev/null
  )";
  SessionManager manager({{"/bin/sh", "-c", script}, {}}, "/workspace", {}, {}, false, {.control = 300ms});
  manager.start(false);
  const auto ready = [](const SessionSnapshot& s) { return s.state() == State::Ready; };
  const auto a = wait_for_snapshot(manager, ready);
  ASSERT_TRUE(a && a->can_set_title());
  const auto b_handle = manager.open(a->target(), "/workspace/b");
  ASSERT_TRUE(b_handle);
  ASSERT_TRUE(wait_for_snapshot(manager, ready, *b_handle));
  manager.read_all();

  ASSERT_TRUE(manager.set_title(a->target(), {"b", "/workspace/b"}, "New B").value_or(false));
  const auto renamed =
      wait_for_snapshot(manager, [](const auto& s) { return s.session_metadata().title == "Normalized B"; }, *b_handle);
  ASSERT_TRUE(renamed);
  EXPECT_FALSE(manager.snapshot()->session_metadata().title);
  const auto renamed_b = take_title_changes(manager);
  ASSERT_EQ(renamed_b.size(), 1u);
  EXPECT_EQ(renamed_b[0].change.target.session_id, "b");
  EXPECT_EQ(renamed_b[0].change.title.value(), "Normalized B");

  ASSERT_TRUE(manager.set_title(a->target(), {"a", "/workspace"}, "Slow").value_or(false));
  const auto overlapping = manager.set_title(renamed->target(), {"a", "/workspace"}, "Later");
  ASSERT_FALSE(overlapping);
  EXPECT_EQ(overlapping.error(), "Wait for the current rename of this session to finish.");
  const auto expired = take_title_changes(manager);
  ASSERT_EQ(expired.size(), 1u);
  ASSERT_FALSE(expired[0].change.title);
  EXPECT_TRUE(expired[0].change.title.error().contains("No response to session/set_title"));
  EXPECT_EQ(manager.snapshot()->state(), State::Ready);
  EXPECT_EQ(manager.snapshot(*b_handle)->state(), State::Ready);
}

TEST(SessionManager, KeepsTheTurnWhenAConfigurationChangeTimesOut) {
  const std::string script = R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1}}'
    IFS= read -r open
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"a","configOptions":[{"id":"fast","name":"Fast","type":"boolean","currentValue":false}]}}'
    IFS= read -r prompt
    IFS= read -r unanswered
    IFS= read -r retry
    printf '%s\n' '{"jsonrpc":"2.0","id":4,"result":{"configOptions":[]}}'
    printf '%s\n' '{"jsonrpc":"2.0","id":5,"result":{"configOptions":[{"id":"fast","name":"Fast","type":"boolean","currentValue":true}]}}'
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{"stopReason":"end_turn"}}'
    cat >/dev/null
  )";
  SessionManager manager({{"/bin/sh", "-c", script}, {}}, "/workspace", {}, {}, false, {.control = 300ms});
  manager.start(false);
  const auto ready = wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Ready; });
  ASSERT_TRUE(ready);
  ASSERT_TRUE(manager.submit_prompt(ready->target(), "Work").value_or(false));
  ASSERT_TRUE(manager.set_config(ready->target(), "fast", true).value_or(false));
  EXPECT_TRUE(manager.snapshot()->has_pending_config());
  const auto expired = wait_for_snapshot(manager, [](const auto& s) { return !s.has_pending_config(); });
  ASSERT_TRUE(expired);
  EXPECT_EQ(expired->state(), State::Running);
  EXPECT_EQ(expired->config_options().at(0).current, acp::ConfigValue{false});
  EXPECT_TRUE(expired->can_set_config());

  ASSERT_TRUE(manager.set_config(ready->target(), "fast", true).value_or(false));
  const auto done = wait_for_snapshot(manager, [](const auto& s) { return s.completed_turns() == 1; });
  ASSERT_TRUE(done);
  EXPECT_EQ(done->state(), State::Ready);
  ASSERT_EQ(done->config_options().size(), 1u);
  EXPECT_EQ(done->config_options()[0].current, acp::ConfigValue{true});
}

TEST(SessionManager, SharesConnectionQuotaAcrossBuffersAndKeepsQuotaTimeoutsLocal) {
  const std::string script = R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"quota":{}}}}'
    IFS= read -r first
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"a"}}'
    IFS= read -r second
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{"sessionId":"b"}}'
    IFS= read -r quota
    case "$quota" in *'"id":4,"method":"quota/status"'*) ;; *) exit 2;; esac
    printf '%s\n' '{"jsonrpc":"2.0","method":"quota/status_update","params":{"pools":[{"poolId":"plan","meters":[{"meterId":"five_hour","usedPercent":42}]}]}}'
    printf '%s\n' '{"jsonrpc":"2.0","id":4,"result":{"pools":[{"poolId":"plan","meters":[{"meterId":"five_hour","usedPercent":50}]}]}}'
    IFS= read -r unanswered
    cat >/dev/null
  )";
  SessionManager manager({{"/bin/sh", "-c", script}, {}}, "/workspace", {}, {}, false, {.control = 300ms});
  manager.start(false);
  const auto ready = [](const SessionSnapshot& s) { return s.state() == State::Ready; };
  const auto a = wait_for_snapshot(manager, ready);
  ASSERT_TRUE(a && a->quota());
  const auto b_handle = manager.open(a->target(), "/workspace/b");
  ASSERT_TRUE(b_handle);
  ASSERT_TRUE(wait_for_snapshot(manager, ready, *b_handle));

  ASSERT_TRUE(manager.refresh_quota(a->target()));
  const auto used = [](double percent) {
    return [percent](const SessionSnapshot& s) {
      const auto& quota = s.quota();
      return quota && quota->pools && !quota->requesting && quota->pools->size() == 1 &&
             quota->pools->front().meters.front().used_percent == percent;
    };
  };
  // The response arrives after the update and replaces it on every buffer of the connection.
  ASSERT_TRUE(wait_for_snapshot(manager, used(50)));
  ASSERT_TRUE(wait_for_snapshot(manager, used(50), *b_handle));

  ASSERT_TRUE(manager.refresh_quota(a->target()));
  // The read is shared, so asking from another buffer does not send a second request.
  ASSERT_TRUE(manager.refresh_quota(manager.snapshot(*b_handle)->target()));
  const auto expired = wait_for_snapshot(
      manager, [](const auto& s) { return s.quota() && s.quota()->error && !s.quota()->requesting; }, *b_handle);
  ASSERT_TRUE(expired);
  EXPECT_TRUE(expired->quota()->error->contains("No response to quota/status"));
  EXPECT_EQ(expired->quota()->pools->front().meters.front().used_percent, 50);
  EXPECT_EQ(expired->state(), State::Ready);
  EXPECT_EQ(manager.snapshot()->state(), State::Ready);
}

TEST(SessionManager, KeepsASharedQuotaReadWhenTheRequestingBufferCloses) {
  const RemovedFile closed{title_flag("quota-requester-closed")};
  const std::string script = R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"quota":{}}}}'
    IFS= read -r first
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"a"}}'
    IFS= read -r second
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{"sessionId":"b"}}'
    IFS= read -r quota
    case "$quota" in *'"id":4,"method":"quota/status"'*) ;; *) exit 2;; esac
    while [ ! -e ')" + closed.path.string() +
                             R"(' ]; do sleep 0.01; done
    printf '%s\n' '{"jsonrpc":"2.0","id":4,"result":{"pools":[{"poolId":"plan","meters":[]}]}}'
    cat >/dev/null
  )";
  SessionManager manager({{"/bin/sh", "-c", script}, {}}, "/workspace", {}, {}, false, {.control = 3s});
  manager.start(false);
  const auto ready = [](const SessionSnapshot& s) { return s.state() == State::Ready; };
  const auto a = wait_for_snapshot(manager, ready);
  ASSERT_TRUE(a);
  const auto b_handle = manager.open(a->target(), "/workspace/b");
  ASSERT_TRUE(b_handle);
  const auto b = wait_for_snapshot(manager, ready, *b_handle);
  ASSERT_TRUE(b);

  ASSERT_TRUE(manager.refresh_quota(a->target()));
  ASSERT_TRUE(manager.close(a->target()));
  // The connection owns the read, so B still waits for it and does not send a second request.
  const auto waiting = manager.snapshot(*b_handle);
  ASSERT_TRUE(waiting && waiting->quota());
  EXPECT_TRUE(waiting->quota()->requesting);
  ASSERT_TRUE(manager.refresh_quota(b->target()));
  std::ofstream{closed.path};

  const auto answered = wait_for_snapshot(
      manager, [](const auto& s) { return s.quota() && s.quota()->pools && !s.quota()->requesting; }, *b_handle);
  ASSERT_TRUE(answered);
  ASSERT_EQ(answered->quota()->pools->size(), 1u);
  EXPECT_EQ(answered->quota()->pools->front().pool_id, "plan");
}

TEST(SessionManager, AppliesATitleOnlyToTheSameSessionAcrossDedicatedConnections) {
  const std::string script = R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"title":{}}}}}'
    IFS= read -r open
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"same"}}'
    while IFS= read -r line; do
      case "$line" in *'"method":"session/set_title"'*) printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{"title":"Renamed"}}' ;; esac
    done
  )";
  const AgentCommand command{{"/bin/sh", "-c", script}, {}, {}, "fixture", ConnectionMode::PerSession};
  SessionManager manager(command, "/workspace/x", {}, {}, false);
  manager.start(false);
  const auto ready = [](const SessionSnapshot& s) { return s.state() == State::Ready; };
  const auto x = wait_for_snapshot(manager, ready);
  ASSERT_TRUE(x);
  const auto y_handle = manager.open(x->target(), "/workspace/y");
  ASSERT_TRUE(y_handle);
  const auto y = wait_for_snapshot(manager, ready, *y_handle);
  ASSERT_TRUE(y && y->session_id() == "same" && y->target().generation != x->target().generation);

  ASSERT_TRUE(manager.set_title(x->target(), {"same", "/workspace/x"}, "Renamed").value_or(false));
  ASSERT_EQ(take_title_changes(manager).size(), 1u);
  EXPECT_EQ(manager.snapshot()->session_metadata().title, "Renamed");
  EXPECT_FALSE(manager.snapshot(*y_handle)->session_metadata().title);
}

TEST(SessionManager, ClosesADedicatedConnectionWithoutWaitingForItsChildToExit) {
  const RemovedFile pid_file{title_flag("stubborn-pid")};
  // The child records its PID and ignores TERM before it answers, so Ready implies both. It also ignores EOF, so the
  // transport reaches SIGKILL only after its grace periods.
  const std::string script = R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1}}'
    IFS= read -r open
    case "$open" in *'/workspace/y'*) echo $$ > ')" +
                             pid_file.path.string() + R"(' ;; esac
    trap '' TERM
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"s"}}'
    exec sleep 30
  )";
  const AgentCommand command{{"/bin/sh", "-c", script}, {}, {}, "fixture", ConnectionMode::PerSession};
  pid_t pid = 0;
  {
    SessionManager manager(command, "/workspace/x", {}, {}, false);
    manager.start(false);
    const auto ready = [](const SessionSnapshot& s) { return s.state() == State::Ready; };
    const auto x = wait_for_snapshot(manager, ready);
    ASSERT_TRUE(x);
    const auto y_handle = manager.open(x->target(), "/workspace/y");
    ASSERT_TRUE(y_handle);
    const auto y = wait_for_snapshot(manager, ready, *y_handle);
    ASSERT_TRUE(y);
    std::ifstream(pid_file.path) >> pid;
    ASSERT_GT(pid, 0);

    ASSERT_TRUE(manager.close(y->target()));
    // The command and the other connection's command return while the closed child is still in its grace period.
    EXPECT_TRUE(manager.connection_command(x->target()));
    EXPECT_EQ(::kill(pid, 0), 0);
  }
  // Manager shutdown waits for retired children.
  EXPECT_EQ(::kill(pid, 0), -1);
}

TEST(SessionManager, ReopensASavedSessionOnlyAfterTheRetiredChildExits) {
  const RemovedFile pid_file{title_flag("session-owner-pid")};
  // The first child owns session s until it exits. A load while that child is alive fails like an agent-side lock.
  const std::string pid_path = pid_file.path.string();
  const std::string script = R"sh(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"loadSession":true}}}'
    IFS= read -r open
    trap '' TERM
    case "$open" in
      *'"method":"session/load"'*)
        if kill -0 "$(cat ')sh" + pid_path + R"sh(')" 2>/dev/null; then
          printf '%s\n' '{"jsonrpc":"2.0","id":2,"error":{"code":-32002,"message":"Session s is locked"}}'
        else
          printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{}}'
        fi ;;
      *)
        echo $$ > ')sh" + pid_path + R"sh('
        printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"s"}}' ;;
    esac
    exec sleep 30
  )sh";
  const AgentCommand command{{"/bin/sh", "-c", script}, {}, {}, "fixture", ConnectionMode::PerSession};
  SessionManager manager(command, "/workspace", {}, {}, false);
  manager.start(false);
  const auto ready = wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Ready; });
  ASSERT_TRUE(ready);
  const auto handle = manager.restart(ready->target(), command, RestartMode::Reopen, false, true);
  ASSERT_TRUE(handle);
  const auto settled = wait_for_snapshot(
      manager,
      [&](const auto& s) {
        return s.target().generation != ready->target().generation &&
               (s.state() == State::Ready || s.state() == State::Failed);
      },
      *handle);
  ASSERT_TRUE(settled);
  EXPECT_EQ(settled->state(), State::Ready);
  EXPECT_EQ(settled->session_id(), "s");
}

TEST(SessionManager, DeletesClosedHistoryOnlyAfterTheRetiredChildExits) {
  const RemovedFile pid_file{title_flag("history-owner-pid")};
  // Buffer y's child writes session s until it exits and ignores EOF and TERM. Buffer x's child refuses to delete s
  // while that child is alive, like an agent that locks history it is still flushing.
  const std::string pid_path = pid_file.path.string();
  const std::string script = R"sh(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"delete":{}}}}}'
    IFS= read -r open
    case "$open" in
      *'/workspace/y'*)
        echo $$ > ')sh" + pid_path + R"sh('
        trap '' TERM
        printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"s"}}'
        exec sleep 30 ;;
    esac
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"x"}}'
    IFS= read -r delete || exit 2
    case "$delete" in *'"method":"session/delete"'*'"sessionId":"s"'*) ;; *) exit 3 ;; esac
    if kill -0 "$(cat ')sh" + pid_path + R"sh(')" 2>/dev/null; then
      printf '%s\n' '{"jsonrpc":"2.0","id":3,"error":{"code":-32010,"message":"History s is locked"}}'
    else
      printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{}}'
    fi
    while IFS= read -r line; do :; done
  )sh";
  const AgentCommand command{{"/bin/sh", "-c", script}, {}, {}, "fixture", ConnectionMode::PerSession};
  SessionManager manager(command, "/workspace/x", {}, {}, false);
  manager.start(false);
  const auto ready = [](const SessionSnapshot& s) { return s.state() == State::Ready; };
  const auto x = wait_for_snapshot(manager, ready);
  ASSERT_TRUE(x);
  const auto y_handle = manager.open(x->target(), "/workspace/y");
  ASSERT_TRUE(y_handle);
  const auto y = wait_for_snapshot(manager, ready, *y_handle);
  ASSERT_TRUE(y);
  manager.read(x->target().handle);

  ASSERT_TRUE(manager.close(y->target()));
  ASSERT_TRUE(manager.delete_history(x->target(), "s").value_or(false));
  std::optional<std::string> deleted;
  TranscriptContent transcript;
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  while (!deleted && std::chrono::steady_clock::now() < deadline) {
    auto publication = manager.read(x->target().handle);
    deleted = publication.deleted_session;
    for (auto& event : publication.events) transcript.add(std::move(event));
    std::this_thread::sleep_for(5ms);
  }
  EXPECT_EQ(deleted, "s");
  for (const auto& entry : transcript.entries()) {
    if (const auto* message = std::get_if<Message>(&entry)) EXPECT_EQ(message->text.find("locked"), std::string::npos);
  }
}

TEST(SessionManager, KeepsADismissedCatalogUntilItsTitleReplyArrives) {
  const auto flag = title_flag("dismissed-title");
  const std::string script = R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"title":{}}}}}'
    IFS= read -r rename
    while [ ! -e ')" + flag.string() +
                             R"(' ]; do sleep 0.01; done
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"title":"Kept"}}'
    cat >/dev/null
  )";
  SessionManager manager({{"/bin/sh", "-c", script}, {}}, "/workspace", {}, {}, false);
  manager.start(false, true);
  const auto catalog =
      wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Closed && s.can_set_title(); });
  ASSERT_TRUE(catalog && catalog->catalog_only());
  const auto handle = catalog->target().handle;

  ASSERT_TRUE(manager.set_title(catalog->target(), {"saved", "/workspace"}, "Kept").value_or(false));
  manager.close_catalog(catalog->target(), {});
  EXPECT_EQ(manager.open_catalog({}, "/workspace"), catalog->target());
  manager.close_catalog(catalog->target(), {});
  EXPECT_TRUE(manager.snapshot(handle));
  std::ofstream(flag) << '\n';
  const auto kept = take_title_changes(manager);
  std::filesystem::remove(flag);
  ASSERT_EQ(kept.size(), 1u);
  EXPECT_EQ(kept[0].change.target.session_id, "saved");
  EXPECT_EQ(kept[0].change.title.value(), "Kept");
  const auto deadline = std::chrono::steady_clock::now() + 3s;
  while (manager.snapshot(handle) && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(5ms);
  EXPECT_FALSE(manager.snapshot(handle));
}

TEST(SessionManager, HandsAPendingCatalogTitleToThePromotedOpen) {
  const std::string script = R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"loadSession":true,"sessionCapabilities":{"title":{}}}}}'
    IFS= read -r rename
    IFS= read -r load
    case "$load" in *'"method":"session/load"'*'"sessionId":"saved"'*) ;; *) exit 2;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"title":"Promoted"}}'
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{}}'
    cat >/dev/null
  )";
  SessionManager manager({{"/bin/sh", "-c", script}, {}}, "/workspace", {}, {}, false);
  manager.start(false, true);
  const auto catalog =
      wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Closed && s.can_set_title(); });
  ASSERT_TRUE(catalog);

  ASSERT_TRUE(manager.set_title(catalog->target(), {"saved", "/workspace"}, "Promoted").value_or(false));
  const auto opened =
      manager.open(catalog->target(), "/workspace", acp::SessionInfo{"saved", "/workspace", "Listed", {}});
  ASSERT_TRUE(opened);
  EXPECT_NE(*opened, catalog->target().handle);
  const auto loaded = wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Ready; }, *opened);
  ASSERT_TRUE(loaded);
  EXPECT_EQ(loaded->session_id(), "saved");
  EXPECT_EQ(loaded->session_metadata().title, "Promoted");
  const auto changes = take_title_changes(manager);
  ASSERT_EQ(changes.size(), 1u);
  EXPECT_EQ(changes[0].change.title.value(), "Promoted");
}

TEST(SessionManager, RejectsClosingAPromotedBufferUntilItsRenameSettles) {
  const auto flag = title_flag("close-title");
  const std::string script = R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"loadSession":true,"sessionCapabilities":{"title":{}}}}}'
    IFS= read -r rename
    IFS= read -r load
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{}}'
    while [ ! -e ')" + flag.string() +
                             R"(' ]; do sleep 0.01; done
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"title":"Settled"}}'
    cat >/dev/null
  )";
  SessionManager manager({{"/bin/sh", "-c", script}, {}}, "/workspace", {}, {}, false);
  manager.start(false, true);
  const auto catalog =
      wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Closed && s.can_set_title(); });
  ASSERT_TRUE(catalog);
  ASSERT_TRUE(manager.set_title(catalog->target(), {"saved", "/workspace"}, "Settled").value_or(false));
  const auto opened =
      manager.open(catalog->target(), "/workspace", acp::SessionInfo{"saved", "/workspace", "Listed", {}});
  ASSERT_TRUE(opened);
  const auto loaded = wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Ready; }, *opened);
  ASSERT_TRUE(loaded);
  EXPECT_EQ(loaded->session_metadata().title, "Listed");
  EXPECT_TRUE(loaded->can_submit());

  const auto rejected = manager.close(loaded->target());
  ASSERT_FALSE(rejected);
  EXPECT_EQ(rejected.error(), "Wait for the session rename to finish.");
  std::ofstream(flag) << '\n';
  const auto settled = take_title_changes(manager);
  std::filesystem::remove(flag);
  ASSERT_EQ(settled.size(), 1u);
  EXPECT_EQ(settled[0].change.title.value(), "Settled");
  EXPECT_EQ(manager.snapshot(*opened)->session_metadata().title, "Settled");
}

TEST(SessionManager, ReportsAPendingTitleWhenADismissedCatalogDisconnects) {
  const auto flag = title_flag("disconnect-title");
  const std::string script = R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"title":{}}}}}'
    IFS= read -r rename
    while [ ! -e ')" + flag.string() +
                             R"(' ]; do sleep 0.01; done
  )";
  SessionManager manager({{"/bin/sh", "-c", script}, {}}, "/workspace", {}, {}, false);
  manager.start(false, true);
  const auto catalog =
      wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Closed && s.can_set_title(); });
  ASSERT_TRUE(catalog);
  const auto handle = catalog->target().handle;
  ASSERT_TRUE(manager.set_title(catalog->target(), {"saved", "/workspace"}, "Lost").value_or(false));
  manager.close_catalog(catalog->target(), {});
  std::ofstream(flag) << '\n';
  const auto failed = take_title_changes(manager);
  std::filesystem::remove(flag);
  ASSERT_EQ(failed.size(), 1u);
  EXPECT_EQ(failed[0].change.target.session_id, "saved");
  ASSERT_FALSE(failed[0].change.title);
  EXPECT_TRUE(failed[0].change.title.error().contains("may have saved it"));
  const auto deadline = std::chrono::steady_clock::now() + 3s;
  while (manager.snapshot(handle) && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(5ms);
  EXPECT_FALSE(manager.snapshot(handle));
}

TEST(SessionManager, AppliesAConfirmedTitleToAQueuedOpen) {
  const std::string script = R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"loadSession":true,"sessionCapabilities":{"title":{}}}}}'
    IFS= read -r first
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"a"}}'
    IFS= read -r load_x
    case "$load_x" in *'"method":"session/load"'*'"sessionId":"x"'*) ;; *) exit 2;; esac
    IFS= read -r rename
    case "$rename" in *'"method":"session/set_title"'*'"sessionId":"y"'*) ;; *) exit 3;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":4,"result":{"title":"New Y"}}'
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{}}'
    IFS= read -r load_y
    case "$load_y" in *'"method":"session/load"'*'"sessionId":"y"'*) ;; *) exit 4;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":5,"result":{}}'
    cat >/dev/null
  )";
  SessionManager manager({{"/bin/sh", "-c", script}, {}}, "/workspace", {}, {}, false);
  manager.start(false);
  const auto ready = [](const SessionSnapshot& s) { return s.state() == State::Ready; };
  const auto a = wait_for_snapshot(manager, ready);
  ASSERT_TRUE(a);
  const auto x = manager.open(a->target(), "/workspace/x", acp::SessionInfo{"x", "/workspace/x", "Old X", {}});
  const auto y = manager.open(a->target(), "/workspace/y", acp::SessionInfo{"y", "/workspace/y", "Old Y", {}});
  ASSERT_TRUE(x && y);
  ASSERT_TRUE(manager.set_title(a->target(), {"y", "/workspace/y"}, "New Y").value_or(false));
  const auto loaded = wait_for_snapshot(manager, ready, *y);
  ASSERT_TRUE(loaded);
  EXPECT_EQ(loaded->session_id(), "y");
  EXPECT_EQ(loaded->session_metadata().title, "New Y");
  EXPECT_EQ(manager.snapshot(*x)->session_metadata().title, "Old X");
}

TEST(SessionManager, RejectsRequestsToALocallyDetachedIdAndRestoresItsRouteOnlyAfterReopen) {
  const std::string script = R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"loadSession":true}}}'
    IFS= read -r first
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"a"}}'
    IFS= read -r second
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{"sessionId":"b"}}'
    IFS= read -r third
    case "$third" in *'"method":"session/new"'*) ;; *) exit 2;; esac
    printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"b","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Detached output"}}}}'
    printf '%s\n' '{"jsonrpc":"2.0","id":"late","method":"elicitation/create","params":{"sessionId":"b","mode":"form","message":"Too late","requestedSchema":{"type":"object"}}}'
    IFS= read -r rejection
    case "$rejection" in *'"id":"late"'*'"code":-32800'*) ;; *) exit 3;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":4,"result":{"sessionId":"c"}}'
    IFS= read -r load
    case "$load" in *'"method":"session/load"'*'"sessionId":"b"'*) ;; *) exit 4;; esac
    printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"b","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Saved B"}}}}'
    printf '%s\n' '{"jsonrpc":"2.0","id":5,"result":{}}'
    while IFS= read -r line; do :; done
  )";
  SessionManager manager({{"/bin/sh", "-c", script}, {}}, "/workspace", {}, {}, false);
  manager.start(false);
  const auto ready = [](const SessionSnapshot& s) { return s.state() == State::Ready; };
  const auto a = wait_for_snapshot(manager, ready);
  ASSERT_TRUE(a);
  const auto b_handle = manager.open(a->target(), "/workspace/b");
  ASSERT_TRUE(b_handle);
  const auto b = wait_for_snapshot(manager, ready, *b_handle);
  ASSERT_TRUE(b);
  ASSERT_TRUE(manager.close(b->target()));
  EXPECT_FALSE(manager.snapshot(*b_handle));

  const auto c = manager.open(a->target(), "/workspace/c");
  ASSERT_TRUE(c);
  ASSERT_TRUE(wait_for_snapshot(manager, ready, *c));
  const auto reopened = manager.open(a->target(), "/workspace/b", acp::SessionInfo{"b", "/workspace/b", {}, {}});
  ASSERT_TRUE(reopened);
  ASSERT_TRUE(wait_for_snapshot(manager, ready, *reopened));
  const auto reopened_view = manager.read(*reopened);
  EXPECT_EQ(reopened_view.snapshot->session_id(), "b");
  ASSERT_EQ(reopened_view.events.size(), 1u);
  EXPECT_EQ(std::get<Message>(reopened_view.events[0]).text, "Saved B");
}

TEST(SessionManager, BlocksDisruptiveActionsOnAWhileBIsBusyAndReopensOnlyAAfterRestart) {
  const std::string script = R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"resume":{}}}}}'
    IFS= read -r first
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"a"}}'
    IFS= read -r second
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{"sessionId":"b"}}'
    IFS= read -r prompt
    printf '%s\n' '{"jsonrpc":"2.0","id":"running","method":"elicitation/create","params":{"sessionId":"b","mode":"form","message":"Finish turn","requestedSchema":{"type":"object"}}}'
    IFS= read -r done
    printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"b","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Local history B"}}}}'
    printf '%s\n' '{"jsonrpc":"2.0","id":4,"result":{"stopReason":"end_turn"}}'
    printf '%s\n' '{"jsonrpc":"2.0","id":"idle","method":"elicitation/create","params":{"sessionId":"b","mode":"form","message":"Idle question","requestedSchema":{"type":"object"}}}'
    IFS= read -r idle
    while IFS= read -r line; do :; done
  )";
  const AgentCommand original{{"/bin/sh", "-c", script}, {}, {}, "fixture"};
  const AgentCommand replacement{{"/bin/sh", "-c", R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":4,"result":{"stopReason":"stale"}}'
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"resume":{}}}}}'
    IFS= read -r resume_a
    case "$resume_a" in *'"method":"session/resume"'*'"sessionId":"a"'*) ;; *) exit 2;; esac
    printf '%s\n' '{"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"b","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Wrong generation"}}}}'
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{}}'
    IFS= read -r resume_b
    case "$resume_b" in *'"method":"session/resume"'*'"sessionId":"b"'*'"cwd":"/workspace/b"'*) ;; *) exit 3;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{}}'
    while IFS= read -r line; do :; done
  )"},
                                 {},
                                 {},
                                 "fixture"};
  SessionManager manager(original, "/workspace", {}, {}, false);
  manager.start(false);
  const auto ready = [](const SessionSnapshot& s) { return s.state() == State::Ready; };
  const auto a = wait_for_snapshot(manager, ready);
  ASSERT_TRUE(a);
  const auto b_handle = manager.open(a->target(), "/workspace/b");
  ASSERT_TRUE(b_handle);
  const auto b = wait_for_snapshot(manager, ready, *b_handle);
  ASSERT_TRUE(b);
  EXPECT_FALSE(manager.restart(a->target(), AgentCommand{}, RestartMode::Reopen, false));
  EXPECT_EQ(manager.snapshot()->target(), a->target());
  ASSERT_TRUE(manager.submit_prompt(b->target(), "B prompt").value_or(false));
  auto question =
      wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Running && s.form(); }, *b_handle);
  ASSERT_TRUE(question && question->elicitation_sequence());

  const auto blocked = manager.restart(a->target(), replacement, RestartMode::Reopen, false);
  ASSERT_FALSE(blocked);
  EXPECT_NE(blocked.error().find("'b'"), std::string::npos);
  EXPECT_FALSE(manager.logout(a->target()));
  EXPECT_FALSE(manager.begin_terminal_auth(a->target()));
  ASSERT_TRUE(manager.answer_elicitation(question->target(), *question->elicitation_sequence(),
                                         acp::FormAction::Accept, acp::FormValues{}));
  question = wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Ready && s.form(); }, *b_handle);
  ASSERT_TRUE(question && question->elicitation_sequence());
  EXPECT_FALSE(manager.restart(a->target(), replacement, RestartMode::Reopen, false));
  ASSERT_TRUE(manager.answer_elicitation(question->target(), *question->elicitation_sequence(),
                                         acp::FormAction::Accept, acp::FormValues{}));

  EXPECT_EQ(manager.restart(a->target(), replacement, RestartMode::Reopen, false), a->target().handle);
  const auto reopened_a = wait_for_snapshot(manager, ready);
  ASSERT_TRUE(reopened_a);
  EXPECT_NE(reopened_a->target().generation, a->target().generation);
  const auto stale = manager.cancel_turn(a->target());
  ASSERT_FALSE(stale);
  EXPECT_EQ(stale.error(), "The session connection changed.");
  auto detached_b = manager.snapshot(*b_handle);
  ASSERT_TRUE(detached_b);
  EXPECT_EQ(detached_b->state(), State::Failed);
  EXPECT_EQ(detached_b->session_id(), "b");
  EXPECT_EQ(detached_b->cwd(), "/workspace/b");
  TranscriptContent transcript;
  read_transcript(transcript, manager, *b_handle);
  ASSERT_EQ(transcript.entries().size(), 5u);
  EXPECT_EQ(std::get<Message>(transcript.entries()[2]).text, "Local history B");
  ASSERT_TRUE(manager.reopen(detached_b->target()));
  const auto reopened_b = wait_for_snapshot(manager, ready, *b_handle);
  ASSERT_TRUE(reopened_b);
  EXPECT_EQ(reopened_b->target().generation, reopened_a->target().generation);
  read_transcript(transcript, manager, *b_handle);
  ASSERT_EQ(transcript.entries().size(), 5u);
  EXPECT_EQ(std::get<Message>(transcript.entries()[2]).text, "Local history B");
  for (const auto index : {1, 3}) {
    const auto& interaction = std::get<acp::InteractionEntry>(transcript.entries()[index]);
    ASSERT_TRUE(interaction.response);
    EXPECT_EQ(interaction.response->outcome, acp::InteractionResolved::Outcome::Answered);
  }
}

TEST(SessionManager, ClosingAQueuedManualReopenCancelsItsReservation) {
  const std::string original = R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"loadSession":true}}}'
    IFS= read -r first
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"s"}}'
    IFS= read -r open
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{"sessionId":"b"}}'
    while IFS= read -r line; do :; done
  )";
  const std::string replacement = R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"loadSession":true}}}'
    IFS= read -r load
    case "$load" in *'"method":"session/load"'*'"sessionId":"s"'*) ;; *) exit 2 ;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":"reopen-a","method":"elicitation/create","params":{"requestId":2,"mode":"form","message":"Restore A?","requestedSchema":{"type":"object"}}}'
    IFS= read -r answer
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{}}'
    IFS= read -r next
    case "$next" in *'"method":"session/new"'*'"cwd":"/c"'*) ;; *) exit 3 ;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{"sessionId":"c"}}'
    while IFS= read -r line; do :; done
  )";
  SessionManager manager({{"/bin/sh", "-c", original}, {}, {}, "fixture"}, "/a", {}, {}, false);
  manager.start(false);
  const auto ready = [](const auto& s) { return s.state() == State::Ready; };
  const auto a = wait_for_snapshot(manager, ready);
  ASSERT_TRUE(a);
  const auto b_handle = manager.open(a->target(), "/b");
  ASSERT_TRUE(b_handle && wait_for_snapshot(manager, ready, *b_handle));
  ASSERT_TRUE(
      manager.restart(a->target(), {{"/bin/sh", "-c", replacement}, {}, {}, "fixture"}, RestartMode::Reopen, false));
  const auto asking = wait_for_snapshot(manager, [](const auto& s) { return s.form() != nullptr; });
  ASSERT_TRUE(asking && asking->elicitation_sequence());
  ASSERT_TRUE(manager.reopen(manager.snapshot(*b_handle)->target()));
  const auto b = manager.snapshot(*b_handle);
  ASSERT_TRUE(b);
  EXPECT_EQ(b->target().generation, asking->target().generation);
  EXPECT_EQ(manager.open(asking->target(), "/b", acp::SessionInfo{"b", "/b", {}, {}}), b_handle);
  ASSERT_TRUE(manager.close(b->target()));
  EXPECT_FALSE(manager.snapshot(*b_handle));
  ASSERT_TRUE(manager.answer_elicitation(asking->target(), *asking->elicitation_sequence(), acp::FormAction::Accept,
                                         acp::FormValues{}));
  const auto restored = wait_for_snapshot(manager, ready);
  ASSERT_TRUE(restored);
  const auto c = manager.open(restored->target(), "/c");
  ASSERT_TRUE(c && wait_for_snapshot(manager, ready, *c));
}

TEST(SessionManager, RejectsRestartWhileAnotherGenerationOwnsTheSavedSession) {
  const std::string original = R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"loadSession":true}}}'
    IFS= read -r first
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"a"}}'
    IFS= read -r second
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{"sessionId":"b"}}'
    while IFS= read -r line; do :; done
  )";
  const AgentCommand dedicated{{"/bin/sh", "-c", R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"loadSession":true}}}'
    IFS= read -r load
    case "$load" in
      *'"method":"session/load"'*'"sessionId":"a"'*)
        printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{}}' ;;
      *'"method":"session/load"'*'"sessionId":"b"'*)
        printf '%s\n' '{"jsonrpc":"2.0","id":"load-b","method":"elicitation/create","params":{"requestId":2,"mode":"form","message":"Load B?","requestedSchema":{"type":"object"}}}'
        IFS= read -r answer
        case "$answer" in *'"id":"load-b"'*'"action":"accept"'*) ;; *) exit 2 ;; esac
        printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{}}'
        IFS= read -r prompt
        case "$prompt" in *'"method":"session/prompt"'*'"sessionId":"b"'*) ;; *) exit 3 ;; esac
        printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{"stopReason":"end_turn"}}' ;;
      *) exit 4 ;;
    esac
    while IFS= read -r line; do :; done
  )"},
                               {},
                               {},
                               "fixture",
                               ConnectionMode::PerSession};
  SessionManager manager({{"/bin/sh", "-c", original}, {}, {}, "fixture"}, "/a", {}, {}, false);
  const auto ready = [](const auto& s) { return s.state() == State::Ready; };
  manager.start(false);
  const auto a = wait_for_snapshot(manager, ready);
  ASSERT_TRUE(a);
  const auto b = manager.open(a->target(), "/b");
  ASSERT_TRUE(b && wait_for_snapshot(manager, ready, *b));
  ASSERT_TRUE(manager.restart(a->target(), dedicated, RestartMode::Reopen, false));
  const auto restored = wait_for_snapshot(manager, ready);
  ASSERT_TRUE(restored);
  const auto detached = manager.snapshot(*b);
  ASSERT_TRUE(detached && detached->state() == State::Failed);
  const auto owner = manager.open(restored->target(), "/b", acp::SessionInfo{"b", "/b", {}, {}});
  ASSERT_TRUE(owner && owner != b);
  const auto opening = wait_for_snapshot(manager, [](const auto& s) { return s.form() != nullptr; }, *owner);
  ASSERT_TRUE(opening && opening->elicitation_sequence());
  EXPECT_NE(opening->target().generation, detached->target().generation);
  EXPECT_NE(opening->target().generation, restored->target().generation);

  for (bool attached : {false, true}) {
    SCOPED_TRACE(attached);
    const auto rejected = manager.restart(detached->target(), dedicated, RestartMode::Reopen, false);
    ASSERT_FALSE(rejected);
    EXPECT_EQ(rejected.error(), "This saved session is already open or opening in another buffer.");
    EXPECT_EQ(manager.snapshot(*b)->target(), detached->target());
    EXPECT_EQ(manager.snapshot(*owner)->target(), opening->target());
    EXPECT_EQ(manager.read_all().size(), 3u);
    if (!attached) {
      ASSERT_TRUE(manager.answer_elicitation(opening->target(), *opening->elicitation_sequence(),
                                             acp::FormAction::Accept, acp::FormValues{}));
      ASSERT_TRUE(wait_for_snapshot(manager, ready, *owner));
    }
  }
  ASSERT_TRUE(manager.submit_prompt(opening->target(), "Still usable").value_or(false));
  ASSERT_TRUE(wait_for_snapshot(manager, ready, *owner));
}

TEST(SessionManager, PreservesAnUncertainV1SubmissionUntilAnExplicitRetry) {
  const auto script = std::string(STARTUP) + R"(
    IFS= read -r prompt || exit 2
    case "$prompt" in *'"method":"session/prompt"'*'"text":"Uncertain input"'*) ;; *) exit 3;; esac
  )";
  SessionManager manager({{"/bin/sh", "-c", script}, {}, {}, "fixture"}, "/workspace", {}, {}, false);
  manager.start(false);
  const auto ready = [](const SessionSnapshot& s) { return s.state() == State::Ready; };
  const auto started = wait_for_snapshot(manager, ready);
  ASSERT_TRUE(started);
  ASSERT_TRUE(manager.submit_prompt(started->target(), "Uncertain input").value_or(false));
  const auto failed = wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Failed; });
  ASSERT_TRUE(failed);
  ASSERT_EQ(failed->unanswered_prompts().size(), 1u);
  const auto pending = failed->unanswered_prompts()[0].number;
  const AgentCommand replacement{{"/bin/sh", "-c", R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"resume":{}}}}}'
    IFS= read -r resume
    case "$resume" in *'"method":"session/resume"'*) ;; *) exit 2;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{}}'
    IFS= read -r retry
    case "$retry" in *'"method":"session/prompt"'*'"text":"Uncertain input"'*) ;; *) exit 3;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{"stopReason":"max_turn_requests"}}'
    while IFS= read -r line; do :; done
  )"},
                                 {},
                                 {},
                                 "fixture"};
  ASSERT_TRUE(manager.restart(failed->target(), replacement, RestartMode::Reopen, false));
  const auto reopened = wait_for_snapshot(manager, ready);
  ASSERT_TRUE(reopened);
  ASSERT_EQ(reopened->unanswered_prompts().size(), 1u);
  EXPECT_EQ(reopened->unanswered_prompts()[0].number, pending);
  EXPECT_EQ(reopened->status(), "Ready");
  ASSERT_TRUE(manager.retry_prompt(reopened->target(), pending).value_or(false));
  ASSERT_TRUE(wait_for_snapshot(manager, [](const auto& s) { return s.status() == "Ready · max_turn_requests"; }));
  EXPECT_TRUE(manager.snapshot()->unanswered_prompts().empty());
}

TEST(SessionManager, ReloadsAChangedModeForRestartAndManualReopen) {
  const AgentCommand shared{{"/bin/sh", "-c", R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"resume":{}}}}}'
    IFS= read -r first
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{"sessionId":"a"}}'
    IFS= read -r second
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{"sessionId":"b"}}'
    while IFS= read -r line; do :; done
  )"},
                            {},
                            {},
                            "fixture"};
  const AgentCommand dedicated{{"/bin/sh", "-c", R"(
    IFS= read -r init
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"resume":{}}}}}'
    IFS= read -r resume
    case "$resume" in *'"method":"session/resume"'*'"sessionId":'*) ;; *) exit 2;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":2,"result":{}}'
    if IFS= read -r extra; then exit 3; fi
  )"},
                               {},
                               {},
                               "fixture",
                               ConnectionMode::PerSession};
  SessionManager manager(shared, "/workspace", {}, {}, false);
  manager.start(false);
  const auto ready = [](const SessionSnapshot& s) { return s.state() == State::Ready; };
  const auto a = wait_for_snapshot(manager, ready);
  ASSERT_TRUE(a);
  const auto b_handle = manager.open(a->target(), "/workspace/b");
  ASSERT_TRUE(b_handle);
  const auto b = wait_for_snapshot(manager, ready, *b_handle);
  ASSERT_TRUE(b);
  EXPECT_EQ(b->target().generation, a->target().generation);

  ASSERT_TRUE(manager.restart(a->target(), dedicated, RestartMode::Reopen, false));
  const auto reopened_a = wait_for_snapshot(manager, ready);
  ASSERT_TRUE(reopened_a);
  const auto disconnected_b = manager.snapshot(*b_handle);
  ASSERT_TRUE(disconnected_b);
  EXPECT_EQ(disconnected_b->state(), State::Failed);
  ASSERT_TRUE(manager.reopen(disconnected_b->target()));
  const auto reopened_b = wait_for_snapshot(manager, ready, *b_handle);
  ASSERT_TRUE(reopened_b);
  EXPECT_NE(reopened_b->target().generation, reopened_a->target().generation);
  EXPECT_EQ(reopened_b->session_id(), "b");
}

}  // namespace
}  // namespace mitten
