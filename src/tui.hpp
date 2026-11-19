#pragma once

#include <string>

#include "agent_config.hpp"

namespace mitten {

int run_tui(AgentCommand command, std::string cwd, std::string resume_id);

}  // namespace mitten
