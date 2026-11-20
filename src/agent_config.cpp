#include "agent_config.hpp"

#include <algorithm>
#include <cstdlib>
#include <glaze/json/read.hpp>
#include <glaze/yaml/read.hpp>
#include <set>
#include <system_error>
#include <utility>

namespace mitten {
namespace config {

struct Preset {
  std::string command;
  std::vector<std::string> args;
  NamedValues env;
  std::vector<McpServer> mcp_servers;
  std::string system_prompt;
  std::vector<std::string> additional_directories;
};

struct File {
  std::map<std::string, Preset, std::less<>> agents;
};

}  // namespace config

namespace {

struct ConfigReadOptions : glz::opts {
  bool validate_trailing_whitespace = true;
};

bool has_nul(std::string_view value) { return value.contains('\0'); }

bool valid_environment(const NamedValues& env) {
  return std::ranges::all_of(env, [](const auto& entry) {
    const auto& [key, value] = entry;
    return !key.empty() && !key.contains('=') && !has_nul(key) && !has_nul(value);
  });
}

bool valid_header_name(std::string_view name) {
  return !name.empty() && std::ranges::all_of(name, [](const unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           std::string_view{"!#$%&'*+-.^`_|~"}.contains(c);
  });
}

bool valid_mcp_server(const McpServer& server) {
  if (server.name.empty() || has_nul(server.name)) {
    return false;
  }
  if (server.type == "stdio") {
    return std::filesystem::path(server.command).is_absolute() && !has_nul(server.command) &&
           !std::ranges::any_of(server.args, has_nul) && valid_environment(server.env) && server.url.empty() &&
           server.headers.empty();
  }
  const auto scheme = server.url.find("://");
  return (server.type == "http" || server.type == "sse") &&
         (server.url.starts_with("https://") || server.url.starts_with("http://")) && server.url.size() > scheme + 3 &&
         !has_nul(server.url) && server.url.find_first_of(" \r\n\t") == std::string::npos && server.command.empty() &&
         server.args.empty() && server.env.empty() && std::ranges::all_of(server.headers, [](const auto& entry) {
           return valid_header_name(entry.first) && !has_nul(entry.second) &&
                  entry.second.find_first_of("\r\n") == std::string::npos;
         });
}

std::expected<std::filesystem::path, std::string> find_config_file(const std::filesystem::path& directory) {
  for (const auto* filename : {"config.yaml", "config.yml", "config.json"}) {
    const auto path = directory / filename;
    std::error_code error;
    const auto status = std::filesystem::symlink_status(path, error);
    if (error && error != std::errc::no_such_file_or_directory) {
      return std::unexpected("Could not check " + path.string() + " (" + error.message() + ")");
    }
    if (std::filesystem::exists(status)) {
      return path;
    }
  }
  return std::unexpected("No agent preset file found. Create " + (directory / "config.yaml").string() + ".");
}

}  // namespace

std::expected<std::filesystem::path, std::string> agent_config_directory() {
  if (const auto* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && std::filesystem::path(xdg).is_absolute()) {
    return std::filesystem::path(xdg) / "mitten";
  }
  if (const auto* home = std::getenv("HOME"); home && *home) {
    return std::filesystem::path(home) / ".config" / "mitten";
  }
  return std::unexpected("Set HOME or an absolute XDG_CONFIG_HOME to find the mitten configuration directory.");
}

std::expected<AgentCommand, std::string> load_agent_preset(const std::filesystem::path& directory,
                                                           std::string_view name) {
  const auto path = find_config_file(directory);
  if (!path) {
    return std::unexpected(path.error());
  }

  std::string contents;
  config::File config;
  const auto filename = path->string();
  const auto error = path->extension() == ".json" ? glz::read_file_json<ConfigReadOptions{}>(config, filename, contents)
                                                  : glz::read_file_yaml(config, filename, contents);
  if (error) {
    return std::unexpected("Could not read " + filename + " (" + glz::format_error(error.ec) + ")");
  }
  const auto found = config.agents.find(name);
  if (found == config.agents.end()) {
    return std::unexpected("Unknown agent preset '" + std::string(name) + "' in " + filename);
  }

  auto& preset = found->second;
  if (preset.command.empty() || has_nul(preset.command) || std::ranges::any_of(preset.args, has_nul)) {
    return std::unexpected("Agent preset '" + std::string(name) + "' has an invalid command or argument");
  }
  if (!valid_environment(preset.env)) {
    return std::unexpected("Agent preset '" + std::string(name) + "' has an invalid environment entry");
  }
  if (std::ranges::any_of(preset.additional_directories, [](const auto& path) {
        return has_nul(path) || !std::filesystem::path(path).is_absolute();
      })) {
    return std::unexpected("Agent preset '" + std::string(name) + "' requires absolute additional_directories");
  }
  std::set<std::string_view> server_names;
  for (const auto& server : preset.mcp_servers) {
    if (!valid_mcp_server(server) || !server_names.insert(server.name).second) {
      return std::unexpected("Agent preset '" + std::string(name) + "' has an invalid or duplicate MCP server");
    }
  }

  auto argv = std::move(preset.args);
  argv.insert(argv.begin(), std::move(preset.command));
  return AgentCommand{
      std::move(argv),
      std::move(preset.env),
      {std::move(preset.mcp_servers), std::move(preset.system_prompt), std::move(preset.additional_directories)}};
}

}  // namespace mitten
