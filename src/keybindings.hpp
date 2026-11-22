#pragma once

#include "agent_config.hpp"

namespace mitten::tui {

NamedValues default_keybindings();
std::expected<NamedValues, std::string> load_keybindings(const std::filesystem::path& directory);

}  // namespace mitten::tui
