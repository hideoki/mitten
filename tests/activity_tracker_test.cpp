#include "activity_tracker.hpp"

#include <gtest/gtest.h>

#include "acp_patch_wire.hpp"

namespace mitten::acp {
namespace {

TEST(ActivityTracker, MergesFieldsAndAppendsContentInUpdateOrder) {
  ActivityTracker tracker;
  const ActivityId id{ActivityKind::Tool, "tool"};
  tracker.append_tool_content(id.id, {.type = "terminal", .terminal_id = "first"});
  tracker.merge(id, {.title = "Read file", .kind = "read", .status = "in_progress"});
  tracker.append_tool_content(id.id, {.type = "terminal", .terminal_id = "second"});
  const auto& completed = tracker.merge(id, {.status = "completed"});
  EXPECT_EQ(completed.activity_id(), id);
  EXPECT_EQ(completed.title, "Read file");
  EXPECT_EQ(completed.kind, "read");
  EXPECT_EQ(completed.status, "completed");
  EXPECT_TRUE(completed.join_content_text);
  ASSERT_TRUE(completed.content);
  ASSERT_EQ(completed.content->size(), 2);
  EXPECT_EQ(completed.content->at(0).terminal_id, "first");
  EXPECT_EQ(completed.content->at(1).terminal_id, "second");

  const auto replacement = std::vector{ToolContent{.type = "terminal", .terminal_id = "replacement"}};
  const auto& replaced = tracker.merge(id, {.content = replacement});
  ASSERT_TRUE(replaced.content);
  ASSERT_EQ(replaced.content->size(), 1);
  EXPECT_EQ(replaced.content->front().terminal_id, "replacement");

  const auto& cleared =
      tracker.merge(id, {.title = clear_patch<std::string>(), .content = clear_patch<std::vector<ToolContent>>()});
  EXPECT_FALSE(cleared.title);
  EXPECT_FALSE(cleared.content);
  EXPECT_EQ(cleared.kind, "read");
}

TEST(ActivityTracker, ReadsPatchFieldsAsOmittedNullValueOrMalformed) {
  using wire::read_patch;
  EXPECT_EQ(read_patch<std::string>({}), Patch<std::string>{});
  EXPECT_EQ(read_patch<std::string>({"null"}), clear_patch<std::string>());
  EXPECT_EQ(read_patch<std::string>({R"("")"}), Patch<std::string>{std::string{}});
  EXPECT_FALSE(read_patch<std::uint64_t>({"-1"}));
}

TEST(ActivityTracker, ScopesRecordsAndEscapeStateToTheActivity) {
  ActivityTracker tracker;
  const ActivityId tool{ActivityKind::Tool, "shared"};
  const ActivityId terminal{ActivityKind::Terminal, "shared"};
  const ActivityId child{ActivityKind::Subagent, "shared"};
  tracker.merge(tool, {.title = "tool"});
  EXPECT_EQ(tracker.append_terminal_output(terminal.id, "first\x1b]52;"), "first");
  tracker.merge(terminal, {.title = "terminal"});
  EXPECT_EQ(tracker.append_terminal_output("other", "untouched"), "untouched");
  EXPECT_EQ(tracker.append_terminal_output(terminal.id,
                                           "hidden\a"
                                           "visible"),
            "visible");
  EXPECT_EQ(tracker.append_terminal_output(terminal.id, "\x1b]52;"), "");
  const auto replacement = tracker.merge_terminal(terminal.id, {}, "replacement\r\n");
  EXPECT_EQ(replacement.terminal_output, "replacement\n");
  EXPECT_EQ(tracker.append_terminal_output(terminal.id, "next"), "next");

  ASSERT_NE(tracker.find(tool), nullptr);
  EXPECT_EQ(tracker.find(tool)->title, "tool");
  ASSERT_NE(tracker.find(terminal), nullptr);
  EXPECT_EQ(tracker.find(terminal)->title, "terminal");
  EXPECT_FALSE(tracker.find(terminal)->terminal_output);
  EXPECT_EQ(tracker.update_subagent_state(child.id, "running"), nullptr);
  EXPECT_EQ(tracker.find(child), nullptr);
  tracker.merge(child, {.title = "child", .cancellable = true});
  const auto* updated = tracker.update_subagent_state(child.id, "idle");
  ASSERT_NE(updated, nullptr);
  EXPECT_EQ(updated->activity_id(), child);
  EXPECT_EQ(updated->title, "child");
  EXPECT_EQ(updated->status, "idle");
  EXPECT_TRUE(tracker.can_cancel(child));
}

TEST(ActivityTracker, IndexesCandidatesAndSuppressesPendingCancellations) {
  ActivityTracker tracker;
  const ActivityId tool{ActivityKind::Tool, "job"};
  const ActivityId terminal{ActivityKind::Terminal, "job"};
  const rpc::Id tool_request{std::int64_t{1}};
  const rpc::Id terminal_request{std::string{"1"}};
  tracker.merge(tool, {.status = "in_progress", .cancellable = true});
  tracker.merge(terminal, {.cancellable = true});
  EXPECT_EQ(tracker.cancellable_activities(), (std::set{tool, terminal}));

  tracker.track_cancellation(tool_request, tool);
  ASSERT_TRUE(tracker.has_pending_cancellations());
  EXPECT_FALSE(tracker.can_cancel(tool));
  EXPECT_TRUE(tracker.can_cancel(terminal));
  tracker.track_cancellation(terminal_request, terminal);
  EXPECT_TRUE(tracker.cancellable_activities().empty());

  tracker.merge(tool, {.status = "failed"});
  tracker.merge(tool, {.status = "in_progress"});
  EXPECT_FALSE(tracker.can_cancel(tool));
  ASSERT_TRUE(tracker.finish_cancellation(tool_request));
  EXPECT_EQ(tracker.cancellable_activities(), std::set{tool});
  EXPECT_FALSE(tracker.finish_cancellation(tool_request));
  EXPECT_TRUE(tracker.has_pending_cancellations());

  tracker.merge(terminal, {.status = "exited"});
  tracker.clear_pending_cancellations();
  EXPECT_FALSE(tracker.has_pending_cancellations());
  EXPECT_FALSE(tracker.finish_cancellation(terminal_request));
  EXPECT_EQ(tracker.cancellable_activities(), std::set{tool});

  ActivityUpdate clear_exit;
  clear_exit.status.emplace(std::nullopt);
  tracker.merge(terminal, std::move(clear_exit));
  tracker.merge(tool, {.cancellable = false});
  EXPECT_EQ(tracker.cancellable_activities(), std::set{terminal});
}

TEST(ActivityTracker, ClearsRecordsCandidatesPendingIdsAndTerminalStateTogether) {
  ActivityTracker tracker;
  const ActivityId terminal{ActivityKind::Terminal, "job"};
  const rpc::Id request{std::int64_t{7}};
  tracker.merge(terminal, {.title = "old process", .cancellable = true});
  tracker.track_cancellation(request, terminal);
  EXPECT_EQ(tracker.append_terminal_output(terminal.id, "\x1b]52;"), "");

  tracker.clear();
  EXPECT_EQ(tracker.find(terminal), nullptr);
  EXPECT_FALSE(tracker.has_pending_cancellations());
  EXPECT_FALSE(tracker.finish_cancellation(request));
  EXPECT_TRUE(tracker.cancellable_activities().empty());

  EXPECT_EQ(tracker.append_terminal_output(terminal.id, "new process"), "new process");
  tracker.merge(terminal, {.cancellable = true});
  ASSERT_NE(tracker.find(terminal), nullptr);
  EXPECT_FALSE(tracker.find(terminal)->title);
  EXPECT_TRUE(tracker.can_cancel(terminal));
}

}  // namespace
}  // namespace mitten::acp
