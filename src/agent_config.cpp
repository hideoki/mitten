#include "agent_config.hpp"

#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <glaze/json/read.hpp>
#include <glaze/yaml/read.hpp>
#include <optional>
#include <set>
#include <system_error>
#include <utility>

namespace mitten {
namespace config {

using Command = std::variant<std::string, std::vector<std::string>>;

struct Preset {
  std::string command;
  std::vector<std::string> args;
  NamedValues env;
  std::vector<McpServer> mcp_servers;
  std::string system_prompt;
  std::optional<std::string> system_prompt_snippet;
  std::vector<std::string> additional_directories;
  AgentSettings agent_settings;
  std::optional<std::string> connection_mode;
};

struct FileOpener {
  std::vector<std::string> extensions;
  std::optional<Command> command;
  bool terminal = false;
};

struct ExternalCommand {
  std::optional<Command> command;
  bool terminal = false;
};

struct File {
  std::optional<std::map<std::string, Preset, std::less<>>> agents;
  std::optional<std::string> spinner_type;
  std::optional<std::string> transcript_detail_level;
  std::optional<int> acp_version;
  std::optional<bool> prompt_history;
  std::optional<bool> always_confirm_quit;
  std::optional<std::string> editing_mode;
  std::optional<Command> editor;
  std::optional<Command> pager;
  std::optional<Command> open_url_command;
  std::optional<std::vector<FileOpener>> file_openers;
  std::optional<ExternalCommand> directory_opener;
  std::optional<std::map<std::string, ExternalCommand>> launchers;
  std::optional<Command> clipboard_command;
};

}  // namespace config
}  // namespace mitten

template <>
struct glz::meta<mitten::config::Preset> {
  using T = mitten::config::Preset;
  static constexpr auto value = glz::object(
      "command", &T::command, "args", &T::args, "env", &T::env, "mcp_servers", &T::mcp_servers, "system_prompt",
      &T::system_prompt, "system_prompt_snippet", &T::system_prompt_snippet, "additional_directories",
      &T::additional_directories, "agent-settings", &T::agent_settings, "connection-mode", &T::connection_mode);
};

template <>
struct glz::meta<mitten::config::File> {
  using T = mitten::config::File;
  static constexpr auto value = glz::object(
      "agents", &T::agents, "spinner-type", &T::spinner_type, "acp-version", &T::acp_version, "editor", &T::editor,
      "pager", &T::pager, "open-url-cmnd", &T::open_url_command, "prompt-history", &T::prompt_history,
      "transcript-detail-level", &T::transcript_detail_level, "file-openers", &T::file_openers, "directory-opener",
      &T::directory_opener, "launchers", &T::launchers, "clipboard-command", &T::clipboard_command,
      "always-confirm-quit", &T::always_confirm_quit, "editing-mode", &T::editing_mode);
};

namespace mitten {

namespace {

constexpr auto CONFIG_YML = "config.yml";
constexpr std::string_view DEFAULT_CONFIG = "spinner-type: braille\n";

struct ConfigReadOptions : glz::opts {
  bool validate_trailing_whitespace = true;
};

bool has_nul(std::string_view value) { return value.contains('\0'); }

std::string extension_key(std::string_view extension) {
  if (extension.starts_with('.')) extension.remove_prefix(1);
  std::string key(extension);
  for (auto& ch : key) {
    if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
  }
  return key;
}

bool assign_command(std::vector<std::string>& argv, std::optional<config::Command> command) {
  if (!command) return true;
  if (auto* executable = std::get_if<std::string>(&*command)) {
    argv.push_back(std::move(*executable));
  } else {
    argv = std::get<std::vector<std::string>>(std::move(*command));
  }
  return !argv.empty() && argv.front().find_first_not_of(" \t\r\n") != std::string::npos &&
         !std::ranges::any_of(argv, has_nul);
}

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

std::expected<bool, std::string> config_file_exists(const std::filesystem::path& path) {
  std::error_code error;
  const auto status = std::filesystem::symlink_status(path, error);
  if (error == std::errc::no_such_file_or_directory) return false;
  if (error) return std::unexpected("Could not check " + path.string() + " (" + error.message() + ")");
  return std::filesystem::exists(status);
}

std::error_code create_default_config(const std::filesystem::path& path) {
  std::error_code error;
  std::filesystem::create_directories(path.parent_path(), error);
  if (error) return error;

  auto temporary = path.string() + ".XXXXXX";
  const int fd = mkstemp(temporary.data());
  if (fd == -1) return {errno, std::generic_category()};

  for (auto remaining = DEFAULT_CONFIG; !remaining.empty();) {
    const auto count = write(fd, remaining.data(), remaining.size());
    if (count == -1 && errno == EINTR) continue;
    if (count <= 0) {
      error = {count == 0 ? EIO : errno, std::generic_category()};
      break;
    }
    remaining.remove_prefix(static_cast<std::size_t>(count));
  }
  if (close(fd) == -1 && !error) error = {errno, std::generic_category()};
  if (!error) {
    // Publish the complete file without replacing a concurrent writer's config.
    std::filesystem::create_hard_link(temporary, path, error);
    if (error == std::errc::file_exists) error.clear();
  }
  std::error_code cleanup_error;
  std::filesystem::remove(temporary, cleanup_error);
  return error;
}

std::expected<config::File, std::string> read_config_file(const std::filesystem::path& path) {
  const auto filename = path.string();
  std::error_code status_error;
  if (!std::filesystem::is_regular_file(path, status_error)) {
    return std::unexpected("Could not read " + filename +
                           (status_error ? " (" + status_error.message() + ")" : " (expected a regular file)"));
  }

  std::string contents;
  config::File config;
  const auto error = path.extension() == ".json" ? glz::read_file_json<ConfigReadOptions{}>(config, filename, contents)
                                                 : glz::read_file_yaml(config, filename, contents);
  if (error) return std::unexpected("Could not read " + filename + " (" + glz::format_error(error.ec) + ")");
  return config;
}

std::expected<AgentCommand, std::string> make_agent_command(config::Preset preset, std::string_view name,
                                                            const std::filesystem::path& directory) {
  if (preset.command.empty() || has_nul(preset.command) || std::ranges::any_of(preset.args, has_nul)) {
    return std::unexpected("Agent preset '" + std::string(name) + "' has an invalid command or argument");
  }
  if (!valid_environment(preset.env)) {
    return std::unexpected("Agent preset '" + std::string(name) + "' has an invalid environment entry");
  }
  std::optional<PromptSnippetReference> system_prompt_snippet;
  if (preset.system_prompt_snippet) {
    const auto& snippet = *preset.system_prompt_snippet;
    if (snippet.empty() || has_nul(snippet) || snippet.contains('/') || snippet.contains('\\')) {
      return std::unexpected("Agent preset '" + std::string(name) + "' requires a valid system_prompt_snippet name");
    }
    if (!preset.system_prompt.empty()) {
      return std::unexpected("Agent preset '" + std::string(name) +
                             "' cannot set both system_prompt and system_prompt_snippet");
    }
    system_prompt_snippet.emplace(directory / "prompts", std::move(*preset.system_prompt_snippet));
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

  auto connection_mode = ConnectionMode::Shared;
  if (preset.connection_mode == "per-session") {
    connection_mode = ConnectionMode::PerSession;
  } else if (preset.connection_mode && preset.connection_mode != "shared") {
    return std::unexpected("Agent preset '" + std::string(name) + "' requires connection-mode shared or per-session");
  }

  auto argv = std::move(preset.args);
  argv.insert(argv.begin(), std::move(preset.command));
  return AgentCommand{
      std::move(argv),
      std::move(preset.env),
      {std::move(preset.mcp_servers), std::move(preset.system_prompt), std::move(preset.additional_directories),
       std::move(preset.agent_settings), std::move(system_prompt_snippet)},
      std::string(name),
      connection_mode};
}

}  // namespace

bool AgentCommand::allows_terminal_auth() const {
  if (argv.empty()) return false;
  const auto program = std::filesystem::path(argv.front()).filename().string();
  constexpr std::string_view wrappers[] = {"ash",  "bash",   "busybox",    "csh",   "dash",  "doas", "docker",
                                           "env",  "fish",   "ksh",        "login", "mosh",  "node", "nu",
                                           "perl", "podman", "powershell", "pwsh",  "rsh",   "ruby", "sh",
                                           "ssh",  "su",     "sudo",       "tcsh",  "xargs", "zsh"};
  return !std::ranges::contains(wrappers, program) &&
         !program.starts_with("python");
}

std::expected<std::filesystem::path, std::string> agent_config_directory() {
  if (const auto* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && std::filesystem::path(xdg).is_absolute()) {
    return std::filesystem::path(xdg) / "mitten";
  }
  if (const auto* home = std::getenv("HOME"); home && *home) {
    return std::filesystem::path(home) / ".config" / "mitten";
  }
  return std::unexpected("Set HOME or an absolute XDG_CONFIG_HOME to find the mitten configuration directory.");
}

std::expected<AppSettings, std::string> load_app_settings(const std::filesystem::path& directory) {
  const auto path = directory / CONFIG_YML;
  const auto exists = config_file_exists(path);
  if (!exists) return std::unexpected(exists.error());
  if (!*exists) {
    if (const auto error = create_default_config(path)) {
      return std::unexpected("Could not create " + path.string() + " (" + error.message() + ")");
    }
  }
  auto config = read_config_file(path);
  if (!config) return std::unexpected(config.error());
  AppSettings settings;
  settings.prompt_history = config->prompt_history.value_or(settings.prompt_history);
  settings.always_confirm_quit = config->always_confirm_quit.value_or(settings.always_confirm_quit);
  settings.acp_version = config->acp_version.value_or(settings.acp_version);
  if (settings.acp_version != 1 && settings.acp_version != 2) {
    return std::unexpected("Invalid acp-version in " + path.string() + ". Use 1 or 2.");
  }
  if (const auto& spinner = config->spinner_type; spinner == "line") {
    settings.spinner_type = SpinnerType::Line;
  } else if (spinner == "circle") {
    settings.spinner_type = SpinnerType::Circle;
  } else if (spinner && spinner != "braille") {
    return std::unexpected("Invalid spinner-type in " + path.string() + ". Use braille, line, or circle.");
  }
  if (const auto& level = config->transcript_detail_level; level == "expanded") {
    settings.transcript_detail_level = TranscriptDetailLevel::Expanded;
  } else if (level == "compact") {
    settings.transcript_detail_level = TranscriptDetailLevel::Compact;
  } else if (level && level != "collapsed") {
    return std::unexpected("Invalid transcript-detail-level in " + path.string() +
                           ". Use expanded, collapsed, or compact.");
  }
  settings.vi_mode = config->editing_mode == "vi";
  if (config->editing_mode && !settings.vi_mode && config->editing_mode != "emacs") {
    return std::unexpected("Invalid editing-mode in " + path.string() + ". Use emacs or vi.");
  }
  if (!assign_command(settings.editor, std::move(config->editor))) {
    return std::unexpected("Invalid editor command in " + path.string());
  }
  if (!assign_command(settings.pager, std::move(config->pager))) {
    return std::unexpected("Invalid pager command in " + path.string());
  }
  if (!assign_command(settings.open_url_command, std::move(config->open_url_command))) {
    return std::unexpected("Invalid open-url-cmnd in " + path.string());
  }
  if (config->file_openers) {
    for (auto& rule : *config->file_openers) {
      ExternalOpener opener{.command = {}, .terminal = rule.terminal};
      if (rule.extensions.empty() || !rule.command || !assign_command(opener.command, std::move(rule.command))) {
        return std::unexpected("Each file-openers entry requires extensions and a command in " + path.string());
      }
      for (const auto& extension : rule.extensions) {
        auto key = extension_key(extension);
        if (key.empty() || key.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-+") != std::string::npos) {
          return std::unexpected("Invalid extension in file-openers in " + path.string());
        }
        if (!settings.file_openers.emplace(std::move(key), opener).second) {
          return std::unexpected("Duplicate extension in file-openers in " + path.string() + ": " + extension);
        }
      }
    }
  }
  if (config->launchers) {
    for (auto& [name, rule] : *config->launchers) {
      ExternalOpener launcher{.command = {}, .terminal = rule.terminal};
      if (name.empty() || std::ranges::any_of(name, [](unsigned char c) { return c <= ' ' || c == 127; }) ||
          !rule.command || !assign_command(launcher.command, std::move(rule.command)) ||
          launcher.command.front().contains("{{")) {
        return std::unexpected("Invalid launcher '" + name + "' in " + path.string());
      }
      settings.launchers.emplace(name, std::move(launcher));
    }
  }
  if (config->directory_opener) {
    auto& rule = *config->directory_opener;
    ExternalOpener opener{.command = {}, .terminal = rule.terminal};
    if (!rule.command || !assign_command(opener.command, std::move(rule.command))) {
      return std::unexpected("Invalid directory-opener in " + path.string());
    }
    settings.directory_opener = std::move(opener);
  }
  if (!assign_command(settings.clipboard_command, std::move(config->clipboard_command))) {
    return std::unexpected("Invalid clipboard-command in " + path.string());
  }
  return settings;
}

const ExternalOpener* AppSettings::file_opener(const std::filesystem::path& path) const {
  const auto found = file_openers.find(extension_key(path.extension().string()));
  return found == file_openers.end() ? nullptr : &found->second;
}

std::expected<AgentCommand, std::string> load_agent_preset(const std::filesystem::path& directory,
                                                           std::string_view name) {
  for (const std::string_view filename : {"config.yaml", CONFIG_YML, "config.json"}) {
    const auto path = directory / filename;
    const auto exists = config_file_exists(path);
    if (!exists) return std::unexpected(exists.error());
    if (!*exists) continue;

    auto config = read_config_file(path);
    if (!config) return std::unexpected(config.error());
    if (filename == CONFIG_YML && !config->agents &&
        (config->spinner_type || config->acp_version || config->editor || config->pager || config->open_url_command ||
         config->prompt_history || config->transcript_detail_level || config->file_openers || config->launchers ||
         config->directory_opener || config->clipboard_command || config->always_confirm_quit ||
         config->editing_mode)) {
      continue;
    }
    if (config->agents) {
      const auto found = config->agents->find(name);
      if (found != config->agents->end()) return make_agent_command(std::move(found->second), name, directory);
    }
    return std::unexpected("Unknown agent preset '" + std::string(name) + "' in " + path.string());
  }
  return std::unexpected("No agent presets found. Add an agents entry in " + (directory / CONFIG_YML).string() + ".");
}

}  // namespace mitten
