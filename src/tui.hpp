#pragma once

#include <functional>
#include <string>

#include "agent_config.hpp"

namespace mitten {

using LoadAgentCommand = std::function<std::expected<AgentCommand, std::string>()>;

int run_tui(AgentCommand command, LoadAgentCommand load_command, std::string cwd, std::string resume_id, bool prefer_v2,
            std::string protocol_log_path, AppSettings settings);

}  // namespace mitten
