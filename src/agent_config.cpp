#include "agent_config.hpp"

#include <algorithm>
#include <cstdlib>
#include <glaze/json/read.hpp>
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

}  // namespace

std::expected<std::filesystem::path, std::string> agent_config_path() {
  if (const auto* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && std::filesystem::path(xdg).is_absolute()) {
    return std::filesystem::path(xdg) / "mitten" / "config.json";
  }
  if (const auto* home = std::getenv("HOME"); home && *home) {
    return std::filesystem::path(home) / ".config" / "mitten" / "config.json";
  }
  return std::unexpected("Set HOME or an absolute XDG_CONFIG_HOME to use agent presets.");
}

std::expected<AgentCommand, std::string> load_agent_preset(const std::filesystem::path& config_path,
                                                           std::string_view name) {
  std::string json;
  config::File config;
  const auto filename = config_path.string();
  if (const auto error = glz::read_file_json<ConfigReadOptions{}>(config, filename, json)) {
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
