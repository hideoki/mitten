#include "session_manager.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <thread>

namespace mitten {
namespace {

using namespace std::chrono_literals;
using acp_v1::Message;
using State = acp_v1::Session::State;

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

  const auto submitted = manager.command(ready->target(), [](auto& session) { return session.submit("Input"); });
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
  ASSERT_EQ(resumed.events.size(), 2);
  EXPECT_EQ(std::get<Message>(resumed.events[0]).text, "Input");
  EXPECT_EQ(std::get<Message>(resumed.events[1]).text, "While paused");
  EXPECT_TRUE(manager.read().events.empty());

  const auto answer =
      manager.command(paused->target(), [](auto& session) { return session.answer_form(acp_v1::FormAction::Accept); });
  ASSERT_TRUE(answer && *answer);
  const auto failed = wait_for_snapshot(manager, [](const auto& s) { return s.state() == State::Failed; });
  ASSERT_TRUE(failed);
  const auto final = manager.read();
  ASSERT_EQ(final.events.size(), 2);
  EXPECT_EQ(std::get<Message>(final.events[0]).text, "Before EOF");
  EXPECT_NE(std::get<Message>(final.events[1]).text.find("exit 0"), std::string::npos);
  EXPECT_EQ(final.snapshot->form(), nullptr);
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
  manager.shutdown();
  EXPECT_EQ(wakes.load(), 1);
  EXPECT_FALSE(manager.command(ready->target(), [](auto& session) { session.cancel(); }));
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
  ASSERT_TRUE(manager.command(a->target(), [](auto& session) { return session.submit("Prompt A"); }).value_or(false));
  const auto b_handle = manager.open(a->target(), "/workspace two");
  ASSERT_TRUE(b_handle);
  ASSERT_NE(*b_handle, a->target().handle);
  const auto opening = wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.form(); }, *b_handle);
  ASSERT_TRUE(opening);
  EXPECT_EQ(opening->state(), State::CreatingSession);
  EXPECT_EQ(opening->form()->message, "Open B?");
  EXPECT_EQ(opening->target().generation, a->target().generation);
  EXPECT_TRUE(manager.read(*b_handle).events.empty());
  ASSERT_TRUE(
      manager.command(opening->target(), [](auto& session) { return session.answer_form(acp_v1::FormAction::Accept); })
          .value());

  const auto b =
      wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.state() == State::Ready; }, *b_handle);
  ASSERT_TRUE(b);
  ASSERT_EQ(a->config_options().size(), 1u);
  EXPECT_EQ(a->config_options()[0].current, acp_v1::ConfigValue{true});
  ASSERT_EQ(b->config_options().size(), 1u);
  EXPECT_EQ(b->config_options()[0].current, acp_v1::ConfigValue{false});
  EXPECT_EQ(b->cwd(), "/workspace two");
  ASSERT_TRUE(manager.command(b->target(), [](auto& session) { return session.submit("Prompt B"); }).value_or(false));

  const auto question = wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.permission(); });
  ASSERT_TRUE(question);
  EXPECT_EQ(question->state(), State::Running);
  EXPECT_EQ(question->permission()->tool_call.title, "A activity");
  EXPECT_EQ(manager.snapshot(*b_handle)->state(), State::Running);
  EXPECT_EQ(manager.snapshot(*b_handle)->permission(), nullptr);
  ASSERT_TRUE(manager.command(a->target(), [](auto& session) { session.choose_permission(0); }));
  const auto completed =
      wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.status() == "Ready · max_turn_requests"; });
  ASSERT_TRUE(completed);
  EXPECT_EQ(manager.snapshot(*b_handle)->state(), State::Ready);

  const auto transcript = [&](const auto& target) {
    return manager.command(target, [](auto& session) { return session.transcript(); }).value();
  };
  const auto a_content = transcript(a->target());
  const auto b_content = transcript(b->target());
  const acp_v1::ActivityId activity{acp_v1::ActivityKind::Tool, "shared"};
  ASSERT_TRUE(a_content.tool(activity));
  ASSERT_TRUE(b_content.tool(activity));
  EXPECT_EQ(a_content.tool(activity)->title, "A activity");
  EXPECT_EQ(b_content.tool(activity)->title, "B activity");
  ASSERT_EQ(a_content.entries().size(), 3u);
  ASSERT_EQ(b_content.entries().size(), 3u);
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
  ASSERT_TRUE(manager.command(a->target(), [](auto& session) { return session.submit("Prompt A"); }).value_or(false));

  const acp_v1::SessionInfo saved{"b", "/workspace other", "Saved B", {}};
  const auto b = manager.open(a->target(), saved.cwd, saved);
  ASSERT_TRUE(b);
  const auto loading = wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.form(); }, *b);
  ASSERT_TRUE(loading);
  EXPECT_EQ(loading->state(), State::LoadingSession);
  EXPECT_EQ(manager.open(a->target(), saved.cwd, saved), b);
  EXPECT_TRUE(manager.read(*b).events.empty());
  ASSERT_TRUE(
      manager.command(loading->target(), [](auto& session) { return session.answer_form(acp_v1::FormAction::Accept); })
          .value());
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
    printf '%s\n' '{"jsonrpc":"2.0","id":3,"result":{}}'
    IFS= read -r next
    case "$next" in *'"method":"session/new"'*) ;; *) exit 2 ;; esac
    printf '%s\n' '{"jsonrpc":"2.0","id":4,"result":{"sessionId":"c"}}'
    while IFS= read -r line; do :; done
  )";
  SessionManager manager({{"/bin/sh", "-c", script}, {}}, "/workspace", {}, {}, false);
  manager.start(false);
  const auto a = wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.state() == State::Ready; });
  ASSERT_TRUE(a);
  const auto b = manager.open(a->target(), "/workspace", acp_v1::SessionInfo{"b", "/workspace", {}, {}});
  ASSERT_TRUE(b);
  const auto c = manager.open(a->target(), "/workspace");
  ASSERT_TRUE(c);
  ASSERT_TRUE(wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.state() == State::Ready; }, *c));
  const auto rejected = manager.read(*b);
  EXPECT_EQ(rejected.snapshot->state(), State::Failed);
  EXPECT_TRUE(rejected.snapshot->session_id().empty());
  ASSERT_EQ(rejected.events.size(), 1u);
  EXPECT_NE(std::get<Message>(rejected.events[0]).text.find("buffer limit"), std::string::npos);
  EXPECT_EQ(manager.snapshot()->session_id(), "a");
  EXPECT_EQ(manager.snapshot(*c)->session_id(), "c");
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
  const acp_v1::SessionInfo saved{"b", "/workspace other", "Saved B", {}};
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
  const auto b = manager.open(a->target(), "/workspace", acp_v1::SessionInfo{"b", "/workspace", {}, {}});
  ASSERT_TRUE(b);
  const auto live = wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.form(); }, *b);
  ASSERT_TRUE(live);
  EXPECT_EQ(live->state(), State::Running);
  EXPECT_EQ(live->form()->message, "Continue?");
  EXPECT_EQ(manager.snapshot()->state(), State::Ready);
  EXPECT_EQ(manager.snapshot()->form(), nullptr);
  const auto resumed = manager.read(*b);
  ASSERT_EQ(resumed.events.size(), 1u);
  EXPECT_EQ(std::get<Message>(resumed.events[0]).text, "History B");
  ASSERT_TRUE(
      manager.command(live->target(), [](auto& session) { return session.answer_form(acp_v1::FormAction::Accept); })
          .value());
  ASSERT_TRUE(wait_for_snapshot(manager, [](const auto& snapshot) { return snapshot.state() == State::Ready; }, *b));
}

}  // namespace
}  // namespace mitten
