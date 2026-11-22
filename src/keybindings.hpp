#pragma once

#include "agent_config.hpp"

namespace mitten::tui {

inline constexpr std::string_view ESCAPE_BINDING = "escape";

NamedValues default_keybindings();
std::expected<NamedValues, std::string> load_keybindings(const std::filesystem::path& directory);

}  // namespace mitten::tui
