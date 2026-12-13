#include "tui_commands.hpp"

#include <gtest/gtest.h>

#include <string_view>
#include <vector>

namespace mitten::tui {
namespace {

std::vector<std::string_view> matching_names(std::string_view text,
                                             LocalCommandScope scope = LocalCommandScope::Commands,
                                             bool display = false) {
  const LocalCommandQuery query(text);
  std::vector<std::string_view> names;
  for (const auto& command : LOCAL_COMMANDS) {
    if (query.matches(command, scope, display)) names.push_back(command.name);
  }
  return names;
}

TEST(TuiLocalCommands, ResolvesOnlyExactLocalNames) {
  const auto* settings = find_local_command("session-settings");
  ASSERT_NE(settings, nullptr);
  EXPECT_EQ(settings->id, LocalCommandId::SessionSettings);
  EXPECT_EQ(&local_command(settings->id), settings);
  EXPECT_EQ(settings->argument, LocalCommandArgument::None);
  EXPECT_EQ(find_local_command("session-set"), nullptr);
  EXPECT_EQ(find_local_command("config"), nullptr);
  EXPECT_EQ(find_local_command("search-history"), nullptr);
  EXPECT_EQ(find_local_command("/help"), nullptr);

  const auto* snippet = find_local_command("snippet");
  ASSERT_NE(snippet, nullptr);
  EXPECT_EQ(snippet->argument, LocalCommandArgument::Snippet);
  const auto* cancel = find_local_command("cancel");
  ASSERT_NE(cancel, nullptr);
  EXPECT_EQ(cancel->binding, LocalCommandBinding::TurnCancel);
}

TEST(TuiLocalCommands, PreservesPrefixOrderAndArgumentMatching) {
  const auto names = matching_names("");
  ASSERT_FALSE(names.empty());
  EXPECT_EQ(names.front(), "help");
  EXPECT_EQ(matching_names("re"),
            (std::vector<std::string_view>{"rename-session", "reopen-session", "reopen-session-with-options",
                                           "reopen-session-with-roots", "restart-agent", "retry-prompt"}));
  EXPECT_EQ(matching_names("attach\t  report.md"), (std::vector<std::string_view>{"attach"}));
  EXPECT_EQ(matching_names("attachments \t"), (std::vector<std::string_view>{"attachments"}));
  EXPECT_TRUE(matching_names("attachments report.md").empty());
  EXPECT_TRUE(matching_names("atta report.md").empty());
  EXPECT_EQ(LocalCommandQuery("restart-agent \t force  ").argument, "force  ");
}

TEST(TuiLocalCommands, RecoveryPaletteKeepsItsAllowlist) {
  using enum LocalCommandScope;
  EXPECT_EQ(matching_names("", Recovery),
            (std::vector<std::string_view>{"debug-info", "dump-event-trace", "restart-agent"}));
  EXPECT_EQ(matching_names("restart-agent force", Recovery), (std::vector<std::string_view>{"restart-agent"}));
  EXPECT_TRUE(matching_names("debug-info unexpected", Recovery).empty());
  EXPECT_TRUE(matching_names("quit", Recovery).empty());
  EXPECT_TRUE(matching_names("collapse-all-details", Recovery).empty());
}

TEST(TuiLocalCommands, RecoveryPaletteAddsDisplayCommandsDuringInteractions) {
  using enum LocalCommandScope;
  EXPECT_EQ(matching_names("", Recovery, true),
            (std::vector<std::string_view>{"collapse-all-details", "compact-all-details", "cycle-all-details",
                                           "debug-info", "dump-event-trace", "expand-all-details", "restart-agent"}));
  EXPECT_TRUE(matching_names("toggle-details", Recovery, true).empty());
  EXPECT_TRUE(matching_names("collapse-all-details now", Recovery, true).empty());
  EXPECT_EQ(matching_names("c", Commands, true), matching_names("c"));
}

TEST(TuiLocalCommands, ReselectsTheSameCandidateWhenTheListChanges) {
  using enum LocalCommandScope;
  const auto during = matching_names("", Recovery, true);
  const auto after = matching_names("", Recovery);
  // An index that remains in range must not select a different command.
  EXPECT_EQ(during[4], "dump-event-trace");
  EXPECT_EQ(after[reselect_by_name(during, 4, after)], "dump-event-trace");
  EXPECT_EQ(after[reselect_by_name(during, 6, after)], "restart-agent");
  EXPECT_EQ(reselect_by_name(during, 1, after), 0);
  EXPECT_EQ(during[reselect_by_name(after, 2, during)], "restart-agent");
  EXPECT_EQ(reselect_by_name(after, 3, during), 0);
  EXPECT_EQ(reselect_by_name(after, 0, {}), 0);
}

}  // namespace
}  // namespace mitten::tui
