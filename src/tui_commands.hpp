#pragma once

#include <algorithm>
#include <array>
#include <string_view>

namespace mitten::tui {

struct CommandSuggestion {
  std::string_view name;
  std::string_view description;
  bool accepts_argument = false;
};

inline constexpr std::string_view SESSION_SETTINGS_COMMAND = "session-settings";
inline constexpr std::string_view CYCLE_MODE_COMMAND = "cycle-mode";
inline constexpr std::string_view CYCLE_DETAILS_COMMAND = "cycle-all-details";

inline constexpr std::array LOCAL_COMMANDS{
    CommandSuggestion{"help", "Show local commands and keybindings"},
    CommandSuggestion{"agent-commands", "Browse agent slash commands"},
    CommandSuggestion{"attach", "Attach a file to the next prompt", true},
    CommandSuggestion{"attachments", "Inspect or remove individual queued attachments"},
    CommandSuggestion{"auth", "List sign-in methods or authenticate with auth ID", true},
    CommandSuggestion{"background", "Inspect and stop background work"},
    CommandSuggestion{"build-info", "Show build information"},
    CommandSuggestion{"cancel", "Cancel the current turn"},
    CommandSuggestion{"clear-prompt-history", "Delete saved prompt history and clear in-memory recall"},
    CommandSuggestion{"close-session", "Close the current session and keep its history"},
    CommandSuggestion{"collapse-all-details", "Collapse transcript details in this buffer"},
    CommandSuggestion{"compact-all-details", "Summarize transcript activity in this buffer"},
    CommandSuggestion{"copy-code", "Copy the fenced code block nearest the visible reply"},
    CommandSuggestion{"copy-reply", "Copy the current agent reply as Markdown"},
    CommandSuggestion{CYCLE_DETAILS_COMMAND, "Cycle transcript detail levels in this buffer"},
    CommandSuggestion{CYCLE_MODE_COMMAND, "Cycle the agent's session modes"},
    CommandSuggestion{"debug-info", "Inspect an internal state snapshot"},
    CommandSuggestion{"detach", "Clear explicit attachments from the next prompt"},
    CommandSuggestion{"dump-event-trace", "Export the recent internal event trace to a file", true},
    CommandSuggestion{"edit-prompt", "Edit the draft in an external editor"},
    CommandSuggestion{"expand-all-details", "Expand transcript details in this buffer"},
    CommandSuggestion{"links", "Open links in the conversation"},
    CommandSuggestion{"logout", "Sign out of the agent"},
    CommandSuggestion{"new-session", "Start a conversation in an optional directory", true},
    CommandSuggestion{"new-session-with-options", "Review options before starting a session", true},
    CommandSuggestion{"new-session-with-roots", "Review options before starting a session", true},
    CommandSuggestion{"plan", "Show the agent's execution plan"},
    CommandSuggestion{"quit", "Exit mitten and stop the agent"},
    CommandSuggestion{"reopen-session", "Reconnect a disconnected buffer"},
    CommandSuggestion{"reopen-session-with-options", "Review options before reconnecting a disconnected buffer"},
    CommandSuggestion{"reopen-session-with-roots", "Review options before reconnecting a disconnected buffer"},
    CommandSuggestion{"restart-agent", "Restart the agent and reopen the session", true},
    CommandSuggestion{"retry-prompt", "Review or retry an unanswered prompt by number", true},
    CommandSuggestion{SESSION_SETTINGS_COMMAND, "Change settings for the current agent session"},
    CommandSuggestion{"sessions", "Browse saved sessions"},
    CommandSuggestion{"snippet", "Insert a saved prompt snippet", true},
    CommandSuggestion{"start-event-trace", "Record recent internal events in memory"},
    CommandSuggestion{"status", "Show connection and session details"},
    CommandSuggestion{"stop-event-trace", "Stop recording internal events"},
    CommandSuggestion{"switch-session", "Switch buffers or open a saved session"},
    CommandSuggestion{"switch-session-with-options", "Select a saved session and review its options"},
    CommandSuggestion{"toggle-details", "Select a conversation heading to expand or collapse"},
    CommandSuggestion{"tools", "Inspect tool calls, output and diffs"},
};

static_assert(LOCAL_COMMANDS.front().name == "help");
static_assert(std::ranges::is_sorted(LOCAL_COMMANDS.begin() + 1, LOCAL_COMMANDS.end(), {}, &CommandSuggestion::name));

}  // namespace mitten::tui
