#pragma once

#include <array>

#include "agent_config.hpp"

namespace mitten::tui {

inline constexpr std::string_view ESCAPE_BINDING = "escape";
inline constexpr std::string_view HISTORY_SEARCH_BINDING = "search-history";

struct ContextBinding {
  std::string_view key;
  std::string_view action;
  std::string_view description;
};

inline constexpr std::array CONTEXT_BINDINGS{
    ContextBinding{"C-r", HISTORY_SEARCH_BINDING, "Search sent prompts or find an older match"},
};

NamedValues default_keybindings();
std::expected<NamedValues, std::string> load_keybindings(const std::filesystem::path& directory);

}  // namespace mitten::tui
