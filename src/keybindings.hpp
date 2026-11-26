#pragma once

#include <array>

#include "agent_config.hpp"

namespace mitten::tui {

inline constexpr std::string_view ESCAPE_BINDING = "escape";
inline constexpr std::string_view TURN_CANCEL_PREFIX = "C-c";
inline constexpr std::string_view TURN_CANCEL_SEQUENCE = "C-c C-c";
inline constexpr std::string_view HISTORY_SEARCH_BINDING = "search-history";
inline constexpr std::string_view TRANSCRIPT_REVERSE_SEARCH_BINDING = "search-transcript-backward";
inline constexpr std::string_view KILL_LINE_START_BINDING = "kill-line-start";
inline constexpr std::string_view KILL_WORD_BACKWARD_BINDING = "kill-word-backward";
inline constexpr std::string_view KILL_WORD_FORWARD_BINDING = "kill-word-forward";
inline constexpr std::string_view REDRAW_BINDING = "redraw";
inline constexpr std::string_view CYCLE_MODE_BINDING = "cycle-mode";
inline constexpr std::string_view SELECT_MODEL_BINDING = "select-model";
inline constexpr std::string_view CATALOG_SEARCH_BINDING = "search-sessions";
inline constexpr std::string_view CATALOG_DELETE_BINDING = "delete-saved-session";

struct ContextBinding {
  std::string_view key;
  std::string_view action;
  std::string_view description;
};

inline constexpr std::array CONTEXT_BINDINGS{
    ContextBinding{"C-r", HISTORY_SEARCH_BINDING, "Search sent prompts or find an older match"},
    ContextBinding{"C-u", KILL_LINE_START_BINDING, "Cut to the start of the input line"},
    ContextBinding{"C-w", KILL_WORD_BACKWARD_BINDING, "Cut the previous word"},
    ContextBinding{"M-d", KILL_WORD_FORWARD_BINDING, "Cut the next word"},
    ContextBinding{"C-l", REDRAW_BINDING, "Redraw the terminal"},
    ContextBinding{"Shift-Tab", CYCLE_MODE_BINDING, "Cycle the agent's session modes"},
    ContextBinding{"M-p", SELECT_MODEL_BINDING, "Open the agent's model choices"},
    ContextBinding{"C-s", CATALOG_SEARCH_BINDING, "Search the transcript forward or search sessions in the catalog"},
    ContextBinding{"C-x C-r", TRANSCRIPT_REVERSE_SEARCH_BINDING, "Search the transcript backward"},
    ContextBinding{"C-x d", CATALOG_DELETE_BINDING, "Remove the selected saved session"},
};

NamedValues default_keybindings();
std::expected<NamedValues, std::string> load_keybindings(const std::filesystem::path& directory);

}  // namespace mitten::tui
