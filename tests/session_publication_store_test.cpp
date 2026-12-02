#include "session_publication_store.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <future>
#include <latch>
#include <thread>

#include "event_trace.hpp"

namespace mitten {
namespace {

using acp_v1::Message;

constexpr SessionHandle FIRST = 1;
constexpr SessionHandle SECOND = 2;

TEST(AttachedSessionTest, ScopesOverlappingIdsToPresetOrFullArgvEvenWithoutDirectory) {
  const AgentIdentity preset{"agent"};
  const AgentIdentity command{std::vector<std::string>{"agent", "--model", "a"}};
  const AgentIdentity other_command{std::vector<std::string>{"agent", "--model", "b"}};
  const AttachedSession open{command, "same-id", "/work"};
  acp_v1::SessionInfo saved{"same-id", "/work"};
  for (const auto& cwd : {"/work", ""}) {
    saved.cwd = cwd;
    EXPECT_TRUE(open.matches(command, saved));
    EXPECT_FALSE(open.matches(other_command, saved));
    EXPECT_FALSE(open.matches(preset, saved, true));
  }
  saved.cwd = "/elsewhere";
  EXPECT_FALSE(open.matches(command, saved));
  EXPECT_TRUE(open.matches(command, saved, true));
}

class SessionPublicationStoreTest : public testing::Test {
protected:
  void publish(SessionHandle handle, std::shared_ptr<const SessionSnapshot> snapshot, std::string message) {
    store.publish(handle,
                  {.snapshot = std::move(snapshot), .events = {Message{Message::Role::Agent, std::move(message)}}},
                  trace);
  }

  SessionPublicationStore store;
  EventTrace trace;
};

TEST_F(SessionPublicationStoreTest, AppendsUnreadEventsAndRetainsTheLatestSnapshot) {
  const auto initial = std::make_shared<const SessionSnapshot>("/initial");
  const auto latest = std::make_shared<const SessionSnapshot>("/latest");
  publish(FIRST, initial, "first chunk");
  EXPECT_EQ(store.snapshot(FIRST), initial);
  publish(FIRST, latest, "second chunk");

  const auto publication = store.read(FIRST);
  EXPECT_EQ(publication.snapshot, latest);
  EXPECT_FALSE(publication.reset_transcript);
  ASSERT_EQ(publication.events.size(), 2u);
  EXPECT_EQ(std::get<Message>(publication.events[0]).text, "first chunk");
  EXPECT_EQ(std::get<Message>(publication.events[1]).text, "second chunk");

  EXPECT_EQ(store.snapshot(FIRST), latest);
  const auto next = store.read(FIRST);
  EXPECT_EQ(next.snapshot, latest);
  EXPECT_TRUE(next.events.empty());
}

TEST_F(SessionPublicationStoreTest, ResetsUnreadTranscriptAndConsumesOneShotReplies) {
  const auto snapshot = std::make_shared<const SessionSnapshot>("/workspace");
  store.publish(FIRST,
                {.snapshot = snapshot,
                 .events = {Message{Message::Role::Agent, "discarded chunk"}},
                 .catalog_reply = acp_v1::CatalogReply{1, acp_v1::SessionPage{}},
                 .recent_sessions = std::vector<acp_v1::SessionInfo>{{"recent", "/workspace", {}, {}}},
                 .deleted_session = "deleted"},
                trace);
  store.publish(FIRST,
                {.snapshot = snapshot,
                 .events = {Message{Message::Role::Agent, "replayed chunk"}},
                 .reset_transcript = true,
                 .catalog_reply = acp_v1::CatalogReply{2, acp_v1::SessionPage{}},
                 .recent_sessions = std::vector<acp_v1::SessionInfo>{}},
                trace);
  publish(FIRST, snapshot, "following chunk");

  const auto publication = store.read(FIRST);
  EXPECT_TRUE(publication.reset_transcript);
  ASSERT_EQ(publication.events.size(), 2u);
  EXPECT_EQ(std::get<Message>(publication.events[0]).text, "replayed chunk");
  EXPECT_EQ(std::get<Message>(publication.events[1]).text, "following chunk");
  ASSERT_TRUE(publication.catalog_reply);
  EXPECT_EQ(publication.catalog_reply->query, rpc::Id{2});
  ASSERT_TRUE(publication.recent_sessions);
  EXPECT_TRUE(publication.recent_sessions->empty());
  EXPECT_EQ(publication.deleted_session, "deleted");

  const auto next = store.read(FIRST);
  EXPECT_FALSE(next.reset_transcript);
  EXPECT_TRUE(next.events.empty());
  EXPECT_FALSE(next.catalog_reply);
  EXPECT_FALSE(next.recent_sessions);
  EXPECT_FALSE(next.deleted_session);
}

TEST_F(SessionPublicationStoreTest, DrainsBuffersIndependentlyAndRemovesPublications) {
  const auto first = std::make_shared<const SessionSnapshot>("/first");
  const auto second = std::make_shared<const SessionSnapshot>("/second");
  publish(FIRST, first, "first buffer");
  publish(SECOND, second, "second buffer");

  const auto first_publication = store.read(FIRST);
  ASSERT_EQ(first_publication.events.size(), 1u);
  EXPECT_EQ(std::get<Message>(first_publication.events[0]).text, "first buffer");

  const auto publications = store.read_all();
  ASSERT_EQ(publications.size(), 2u);
  EXPECT_EQ(publications.at(FIRST).snapshot, first);
  EXPECT_TRUE(publications.at(FIRST).events.empty());
  EXPECT_EQ(publications.at(SECOND).snapshot, second);
  ASSERT_EQ(publications.at(SECOND).events.size(), 1u);
  EXPECT_EQ(std::get<Message>(publications.at(SECOND).events[0]).text, "second buffer");
  EXPECT_TRUE(store.read(SECOND).events.empty());

  publish(FIRST, first, "discarded on removal");
  store.remove(FIRST);
  EXPECT_FALSE(store.snapshot(FIRST));
  EXPECT_FALSE(store.read(FIRST).snapshot);
  const auto remaining = store.read_all();
  ASSERT_EQ(remaining.size(), 1u);
  EXPECT_EQ(remaining.at(SECOND).snapshot, second);
}

TEST_F(SessionPublicationStoreTest, CoalescesWakesAndPrimesNewSubscriptions) {
  const auto snapshot = std::make_shared<const SessionSnapshot>("/workspace");
  int original_wakes = 0;
  int replacement_wakes = 0;
  store.subscribe([&] { ++original_wakes; });
  publish(FIRST, snapshot, "first buffer");
  publish(SECOND, snapshot, "second buffer");
  EXPECT_EQ(store.snapshot(FIRST), snapshot);
  EXPECT_EQ(original_wakes, 1);

  store.subscribe([&] { ++replacement_wakes; });
  EXPECT_EQ(replacement_wakes, 1);
  store.read_all();
  store.remove(FIRST);
  EXPECT_EQ(replacement_wakes, 2);
  EXPECT_FALSE(store.read(FIRST).snapshot);
  publish(SECOND, snapshot, "while subscribed");
  EXPECT_EQ(replacement_wakes, 3);
  EXPECT_EQ(original_wakes, 1);

  store.subscribe({});
  publish(SECOND, snapshot, "while unsubscribed");
  EXPECT_EQ(replacement_wakes, 3);
  store.subscribe([&] { ++replacement_wakes; });
  EXPECT_EQ(replacement_wakes, 4);
  const auto resumed = store.read(SECOND);
  ASSERT_EQ(resumed.events.size(), 2u);
  EXPECT_EQ(std::get<Message>(resumed.events[0]).text, "while subscribed");
  EXPECT_EQ(std::get<Message>(resumed.events[1]).text, "while unsubscribed");
}

TEST_F(SessionPublicationStoreTest, DebugSnapshotsShareTheWakeAndKeepOnlyTheLatestResult) {
  int wakes = 0;
  store.subscribe([&] {
    ++wakes;
    if (wakes == 2) EXPECT_TRUE(store.try_claim_debug_request());
  });
  store.read_all();

  EXPECT_TRUE(store.try_claim_debug_request());
  EXPECT_FALSE(store.try_claim_debug_request());
  store.publish_debug({.request = 1, .collection_delay = {}, .buffer_count = 0, .connection_count = 0});
  EXPECT_EQ(wakes, 2);
  EXPECT_FALSE(store.try_claim_debug_request());
  store.publish_debug({.request = 2, .collection_delay = {}, .buffer_count = 0, .connection_count = 0});
  EXPECT_EQ(wakes, 2);

  const auto debug = store.take_debug_snapshot();
  ASSERT_TRUE(debug);
  EXPECT_EQ(debug->request, 2u);
  EXPECT_FALSE(store.take_debug_snapshot());
  const auto snapshot = std::make_shared<const SessionSnapshot>("/workspace");
  publish(FIRST, snapshot, "after consuming debug snapshot");
  EXPECT_EQ(wakes, 2);
  store.read_all();
  publish(FIRST, snapshot, "after acknowledging the repaint");
  EXPECT_EQ(wakes, 3);

  EXPECT_TRUE(store.try_claim_debug_request());
  store.publish_debug({.request = 3, .collection_delay = {}, .buffer_count = 0, .connection_count = 0});
  store.read_all();
  const auto next = store.take_debug_snapshot();
  ASSERT_TRUE(next);
  EXPECT_EQ(next->request, 3u);
}

TEST_F(SessionPublicationStoreTest, DebugReadSkipsBusyPublicationLockAndKeepsResult) {
  ASSERT_TRUE(store.try_claim_debug_request());
  store.publish_debug({.request = 1, .collection_delay = {}, .buffer_count = 0, .connection_count = 0});
  std::promise<void> callback_entered;
  auto entered = callback_entered.get_future();
  std::latch callback_can_return{1};
  std::thread subscribing([&] {
    store.subscribe([&] {
      callback_entered.set_value();
      callback_can_return.wait();
    });
  });
  if (entered.wait_for(std::chrono::seconds(2)) != std::future_status::ready) {
    callback_can_return.count_down();
    subscribing.join();
    FAIL() << "Subscription did not wake the callback";
  }
  auto reader = std::async(std::launch::async, [&] { return store.take_debug_snapshot(); });
  const auto status = reader.wait_for(std::chrono::seconds(2));
  callback_can_return.count_down();
  subscribing.join();
  store.subscribe({});

  EXPECT_EQ(status, std::future_status::ready);
  EXPECT_FALSE(reader.get());
  const auto result = store.take_debug_snapshot();
  ASSERT_TRUE(result);
  EXPECT_EQ(result->request, 1u);
}

}  // namespace
}  // namespace mitten
