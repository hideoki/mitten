#pragma once

#include <array>
#include <string_view>

namespace mitten::tui {

struct CommandSuggestion {
  std::string_view name;
  std::string_view description;
  bool accepts_argument = false;
};

inline constexpr std::string_view SESSION_SETTINGS_COMMAND = "session-settings";

inline constexpr std::array LOCAL_COMMANDS{
    CommandSuggestion{"help", "Show local commands and keybindings"},
    CommandSuggestion{"agent-commands", "Browse agent slash commands"},
    CommandSuggestion{"status", "Show connection and session details"},
    CommandSuggestion{"build-info", "Show build information"},
    CommandSuggestion{"sessions", "Browse saved sessions"},
    CommandSuggestion{"restart-agent", "Restart the agent and reopen the session", true},
    CommandSuggestion{"retry-prompt", "Review or resend an unanswered ACP v2 prompt by number", true},
    CommandSuggestion{"new-session", "Start a new conversation in the current directory"},
    CommandSuggestion{"close-session", "Close the current session and keep its history"},
    CommandSuggestion{SESSION_SETTINGS_COMMAND, "Change settings for the current agent session"},
    CommandSuggestion{"tools", "Inspect tool calls, output and diffs"},
    CommandSuggestion{"background", "Inspect and stop background work"},
    CommandSuggestion{"toggle-details", "Select a conversation heading to expand or collapse"},
    CommandSuggestion{"links", "Open files linked in the conversation"},
    CommandSuggestion{"plan", "Show the agent's execution plan"},
    CommandSuggestion{"edit-prompt", "Edit the draft in an external editor"},
    CommandSuggestion{"snippet", "Insert a saved prompt snippet", true},
    CommandSuggestion{"attach", "Attach a file to the next prompt", true},
    CommandSuggestion{"detach", "Clear attachments from the next prompt"},
    CommandSuggestion{"cancel", "Cancel the current turn"},
    CommandSuggestion{"auth", "List sign-in methods or authenticate with auth ID", true},
    CommandSuggestion{"logout", "Sign out of the agent"},
    CommandSuggestion{"quit", "Exit mitten and stop the agent"},
};

}  // namespace mitten::tui
