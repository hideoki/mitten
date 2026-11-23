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
std::shared_ptr<const SessionSnapshot> wait_for_snapshot(const SessionManager& manager, Predicate predicate) {
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  do {
    auto snapshot = manager.snapshot();
    if (predicate(*snapshot)) return snapshot;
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

}  // namespace
}  // namespace mitten
