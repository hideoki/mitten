#pragma once

#include "agent_config.hpp"

namespace mitten::tui {

NamedValues default_keybindings();
struct KeybindingSettings {
  NamedValues bindings;
  bool vi_mode = false;
};

std::expected<KeybindingSettings, std::string> load_keybindings(const std::filesystem::path& directory);

}  // namespace mitten::tui
