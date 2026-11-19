#pragma once

#include <expected>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace mitten {

using NamedValues = std::map<std::string, std::string, std::less<>>;

struct McpServer {
  std::string name;
  std::string type = "stdio";
  std::string command;
  std::vector<std::string> args;
  NamedValues env;
  std::string url;
  NamedValues headers;
};

struct AgentCommand {
  std::vector<std::string> argv;
  NamedValues env;
  std::vector<McpServer> mcp_servers{};
};

std::expected<std::filesystem::path, std::string> agent_config_directory();
std::expected<AgentCommand, std::string> load_agent_preset(const std::filesystem::path& directory,
                                                           std::string_view name);

}  // namespace mitten
