#include "agent_config.hpp"

#include <algorithm>
#include <cstdlib>
#include <glaze/json/read.hpp>
#include <glaze/yaml/read.hpp>
#include <system_error>
#include <utility>

namespace mitten {
namespace config {

struct Preset {
  std::string command;
  std::vector<std::string> args;
  decltype(AgentCommand::env) env;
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
  return std::unexpected("Set HOME or an absolute XDG_CONFIG_HOME to use agent presets.");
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
  for (const auto& [key, value] : preset.env) {
    if (key.empty() || key.contains('=') || has_nul(key) || has_nul(value)) {
      return std::unexpected("Agent preset '" + std::string(name) + "' has an invalid environment entry");
    }
  }

  auto argv = std::move(preset.args);
  argv.insert(argv.begin(), std::move(preset.command));
  return AgentCommand{std::move(argv), std::move(preset.env)};
}

}  // namespace mitten
