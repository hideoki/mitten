#pragma once

#include <string>

#include "agent_config.hpp"

namespace mitten {

int run_tui(AgentCommand command, std::string cwd);

}  // namespace mitten
