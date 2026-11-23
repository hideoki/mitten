#pragma once

#include <functional>

#include "agent_config.hpp"

namespace mitten {

std::expected<void, std::string> run_interactive_command(AgentCommand command, std::string_view action,
                                                         const std::function<void()>& on_wait = {},
                                                         std::string_view cwd = {});

}  // namespace mitten
