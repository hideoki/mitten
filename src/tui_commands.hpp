#pragma once

#include <algorithm>
#include <array>
#include <span>
#include <string_view>
#include <utility>

namespace mitten::tui {

enum class LocalCommandId {
  Help,
  AgentCommands,
  Attach,
  Attachments,
  Auth,
  Background,
  BuildInfo,
  Cancel,
  CancelScheduledPrompt,
  ClearPromptHistory,
  CloseSession,
  CollapseAllDetails,
  CompactAllDetails,
  CopyCode,
  CopyReply,
  CycleAllDetails,
  CycleMode,
  DebugInfo,
  Detach,
  DumpEventTrace,
  EditPrompt,
  ExpandAllDetails,
  Launcher,
  Links,
  Logout,
  NewSession,
  NewSessionWithOptions,
  Plan,
  Quit,
  Quota,
  RenameSession,
  ReopenSession,
  ReopenSessionWithOptions,
  RestartAgent,
  RetryPrompt,
  SchedulePrompt,
  SessionSettings,
  Snippet,
  StartEventTrace,
  Status,
  StopEventTrace,
  SwitchSession,
  SwitchSessionWithOptions,
  ToggleDetails,
  Tools,
  Count,
};

enum class LocalCommandArgument { None, Text, Name, Directory };
// Display commands change only how the transcript is shown, so they stay available during pending interactions.
enum class LocalCommandBinding { Local, Always, BufferPicker, Display, Prompt, TurnCancel };
enum class LocalCommandScope { Commands, Recovery };

struct LocalCommand {
  LocalCommandId id;
  std::string_view name;
  std::string_view description;
  LocalCommandArgument argument = LocalCommandArgument::None;
  LocalCommandBinding binding = LocalCommandBinding::Local;
  LocalCommandScope scope = LocalCommandScope::Commands;

  constexpr bool accepts_argument() const { return argument != LocalCommandArgument::None; }
};

inline constexpr std::array LOCAL_COMMANDS{
    LocalCommand{LocalCommandId::Help, "help", "Show local commands and keybindings"},
    LocalCommand{LocalCommandId::AgentCommands, "agent-commands", "Browse agent slash commands"},
    LocalCommand{LocalCommandId::Attach, "attach", "Attach a file to the next prompt", LocalCommandArgument::Text},
    LocalCommand{LocalCommandId::Attachments, "attachments", "Inspect or remove individual queued attachments"},
    LocalCommand{LocalCommandId::Auth, "auth", "List sign-in methods or authenticate with auth ID",
                 LocalCommandArgument::Text},
    LocalCommand{LocalCommandId::Background, "background", "Inspect and stop background work"},
    LocalCommand{LocalCommandId::BuildInfo, "build-info", "Show build information"},
    LocalCommand{LocalCommandId::Cancel, "cancel", "Cancel the current turn", LocalCommandArgument::None,
                 LocalCommandBinding::TurnCancel},
    LocalCommand{LocalCommandId::CancelScheduledPrompt, "cancel-scheduled-prompt",
                 "Cancel the prompt scheduled for this session"},
    LocalCommand{LocalCommandId::ClearPromptHistory, "clear-prompt-history",
                 "Delete saved prompt history and clear in-memory recall"},
    LocalCommand{LocalCommandId::CloseSession, "close-session", "Close the current session and keep its history",
                 LocalCommandArgument::None, LocalCommandBinding::BufferPicker},
    LocalCommand{LocalCommandId::CollapseAllDetails, "collapse-all-details",
                 "Collapse transcript details in this buffer", LocalCommandArgument::None,
                 LocalCommandBinding::Display},
    LocalCommand{LocalCommandId::CompactAllDetails, "compact-all-details",
                 "Summarize transcript activity in this buffer", LocalCommandArgument::None,
                 LocalCommandBinding::Display},
    LocalCommand{LocalCommandId::CopyCode, "copy-code", "Copy the fenced code block nearest the visible reply"},
    LocalCommand{LocalCommandId::CopyReply, "copy-reply", "Copy the current agent reply as Markdown"},
    LocalCommand{LocalCommandId::CycleAllDetails, "cycle-all-details", "Cycle transcript detail levels in this buffer",
                 LocalCommandArgument::None, LocalCommandBinding::Display},
    LocalCommand{LocalCommandId::CycleMode, "cycle-mode", "Cycle the agent's session modes", LocalCommandArgument::None,
                 LocalCommandBinding::Prompt},
    LocalCommand{LocalCommandId::DebugInfo, "debug-info", "Inspect an internal state snapshot",
                 LocalCommandArgument::None, LocalCommandBinding::Local, LocalCommandScope::Recovery},
    LocalCommand{LocalCommandId::Detach, "detach", "Clear explicit attachments from the next prompt"},
    LocalCommand{LocalCommandId::DumpEventTrace, "dump-event-trace", "Export the recent internal event trace to a file",
                 LocalCommandArgument::Text, LocalCommandBinding::Local, LocalCommandScope::Recovery},
    LocalCommand{LocalCommandId::EditPrompt, "edit-prompt", "Edit the draft in an external editor"},
    LocalCommand{LocalCommandId::ExpandAllDetails, "expand-all-details", "Expand transcript details in this buffer",
                 LocalCommandArgument::None, LocalCommandBinding::Display},
    LocalCommand{LocalCommandId::Launcher, "launcher", "Run a configured tool in the session directory",
                 LocalCommandArgument::Name},
    LocalCommand{LocalCommandId::Links, "links", "Open links in the conversation"},
    LocalCommand{LocalCommandId::Logout, "logout", "Sign out of the agent"},
    LocalCommand{LocalCommandId::NewSession, "new-session", "Start a conversation in an optional directory",
                 LocalCommandArgument::Directory},
    LocalCommand{LocalCommandId::NewSessionWithOptions, "new-session-with-options",
                 "Choose the directory, roots and system prompt for a new session", LocalCommandArgument::Directory},
    LocalCommand{LocalCommandId::Plan, "plan", "Show the agent's execution plan"},
    LocalCommand{LocalCommandId::Quit, "quit", "Exit mitten and stop the agent", LocalCommandArgument::None,
                 LocalCommandBinding::Always},
    LocalCommand{LocalCommandId::Quota, "quota", "Show the agent account's usage limits and reset times"},
    LocalCommand{LocalCommandId::RenameSession, "rename-session", "Change the agent's title for the current session"},
    LocalCommand{LocalCommandId::ReopenSession, "reopen-session", "Reconnect a disconnected buffer"},
    LocalCommand{LocalCommandId::ReopenSessionWithOptions, "reopen-session-with-options",
                 "Review roots and system prompt before reconnecting"},
    LocalCommand{LocalCommandId::RestartAgent, "restart-agent", "Restart the agent and reopen the session",
                 LocalCommandArgument::Text, LocalCommandBinding::Local, LocalCommandScope::Recovery},
    LocalCommand{LocalCommandId::RetryPrompt, "retry-prompt", "Review or retry an unanswered prompt by number",
                 LocalCommandArgument::Text},
    LocalCommand{LocalCommandId::SchedulePrompt, "schedule-prompt",
                 "Schedule, review or edit a prompt to send to this session at a set time"},
    LocalCommand{LocalCommandId::SessionSettings, "session-settings", "Change settings for the current agent session"},
    LocalCommand{LocalCommandId::Snippet, "snippet", "Insert a saved prompt snippet", LocalCommandArgument::Name},
    LocalCommand{LocalCommandId::StartEventTrace, "start-event-trace", "Record recent internal events in memory"},
    LocalCommand{LocalCommandId::Status, "status", "Show connection and session details"},
    LocalCommand{LocalCommandId::StopEventTrace, "stop-event-trace", "Stop recording internal events"},
    LocalCommand{LocalCommandId::SwitchSession, "switch-session", "Switch sessions or open a saved session",
                 LocalCommandArgument::None, LocalCommandBinding::Always},
    LocalCommand{LocalCommandId::SwitchSessionWithOptions, "switch-session-with-options",
                 "Select a saved session and review its options"},
    LocalCommand{LocalCommandId::ToggleDetails, "toggle-details",
                 "Select a conversation heading to expand or collapse"},
    LocalCommand{LocalCommandId::Tools, "tools", "Inspect tool calls, output and diffs"},
};

static_assert([] {
  if (LOCAL_COMMANDS.size() != static_cast<std::size_t>(LocalCommandId::Count) ||
      LOCAL_COMMANDS.front().id != LocalCommandId::Help)
    return false;
  for (std::size_t i = 0; i < LOCAL_COMMANDS.size(); ++i) {
    const auto& command = LOCAL_COMMANDS[i];
    if (static_cast<std::size_t>(command.id) != i || command.name.empty() || command.description.empty()) return false;
    if (i > 0 && command.name == LOCAL_COMMANDS.front().name) return false;
    if (i > 1 && command.name <= LOCAL_COMMANDS[i - 1].name) return false;
  }
  return true;
}());

constexpr const LocalCommand& local_command(LocalCommandId id) { return LOCAL_COMMANDS[static_cast<std::size_t>(id)]; }

constexpr const LocalCommand* find_local_command(std::string_view name) {
  const auto found = std::ranges::find(LOCAL_COMMANDS, name, &LocalCommand::name);
  return found == LOCAL_COMMANDS.end() ? nullptr : &*found;
}

// Vim's names for commands on the vi command line, or null for any other name.
constexpr const LocalCommand* find_vi_command(std::string_view name) {
  constexpr std::array NAMES{
      std::pair{std::string_view("b"), LocalCommandId::SwitchSession},
      std::pair{std::string_view("bd"), LocalCommandId::CloseSession},
      std::pair{std::string_view("buffers"), LocalCommandId::SwitchSession},
      std::pair{std::string_view("enew"), LocalCommandId::NewSession},
      std::pair{std::string_view("h"), LocalCommandId::Help},
      std::pair{std::string_view("ls"), LocalCommandId::SwitchSession},
      std::pair{std::string_view("q"), LocalCommandId::Quit},
      std::pair{std::string_view("q!"), LocalCommandId::Quit},
      std::pair{std::string_view("qa"), LocalCommandId::Quit},
      std::pair{std::string_view("qa!"), LocalCommandId::Quit},
      std::pair{std::string_view("wq"), LocalCommandId::Quit},
      std::pair{std::string_view("x"), LocalCommandId::Quit},
  };
  const auto found = std::ranges::find(NAMES, name, [](const auto& entry) { return entry.first; });
  return found == NAMES.end() ? nullptr : &local_command(found->second);
}

struct LocalCommandQuery {
  explicit constexpr LocalCommandQuery(std::string_view query)
      : separator(query.find_first_of(" \t")),
        name(query.substr(0, separator)),
        argument(query.substr(std::min(query.find_first_not_of(" \t", separator), query.size()))) {}

  // The recovery palette adds display commands while the agent waits for an interaction answer.
  constexpr bool matches(const LocalCommand& command, LocalCommandScope scope, bool display = false) const {
    if (scope == LocalCommandScope::Recovery && command.scope != LocalCommandScope::Recovery &&
        !(display && command.binding == LocalCommandBinding::Display))
      return false;
    return separator == std::string_view::npos
               ? command.name.starts_with(name)
               : command.name == name && (argument.empty() || command.accepts_argument());
  }

  std::size_t separator;
  std::string_view name;
  std::string_view argument;
};

// Keeps the selected candidate by name when the candidate list changes, or selects the first candidate.
constexpr int reselect_by_name(std::span<const std::string_view> before, int selected,
                               std::span<const std::string_view> after) {
  if (selected < 0 || selected >= std::ssize(before)) return 0;
  const auto found = std::ranges::find(after, before[selected]);
  return found == after.end() ? 0 : static_cast<int>(found - after.begin());
}

}  // namespace mitten::tui
