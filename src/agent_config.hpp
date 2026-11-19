#pragma once

#include <expected>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace mitten {

struct AgentCommand {
  std::vector<std::string> argv;
  std::map<std::string, std::string, std::less<>> env;
};

std::expected<std::filesystem::path, std::string> agent_config_directory();
std::expected<AgentCommand, std::string> load_agent_preset(const std::filesystem::path& directory,
                                                           std::string_view name);

}  // namespace mitten
