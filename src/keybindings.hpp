#pragma once

#include <array>

#include "agent_config.hpp"

namespace mitten::tui {

inline constexpr std::string_view ESCAPE_BINDING = "escape";
inline constexpr std::string_view HISTORY_SEARCH_BINDING = "search-history";
inline constexpr std::string_view KILL_LINE_START_BINDING = "kill-line-start";
inline constexpr std::string_view KILL_WORD_BACKWARD_BINDING = "kill-word-backward";
inline constexpr std::string_view KILL_WORD_FORWARD_BINDING = "kill-word-forward";
inline constexpr std::string_view REDRAW_BINDING = "redraw";

struct ContextBinding {
  std::string_view key;
  std::string_view action;
  std::string_view description;
};

inline constexpr std::array CONTEXT_BINDINGS{
    ContextBinding{"C-r", HISTORY_SEARCH_BINDING, "Search sent prompts or find an older match"},
    ContextBinding{"C-u", KILL_LINE_START_BINDING, "Cut to the start of the prompt line"},
    ContextBinding{"C-w", KILL_WORD_BACKWARD_BINDING, "Cut the previous word in the prompt"},
    ContextBinding{"M-d", KILL_WORD_FORWARD_BINDING, "Cut the next word in the prompt"},
    ContextBinding{"C-l", REDRAW_BINDING, "Redraw the terminal"},
};

NamedValues default_keybindings();
std::expected<NamedValues, std::string> load_keybindings(const std::filesystem::path& directory);

}  // namespace mitten::tui
