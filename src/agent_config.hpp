#pragma once

#include <expected>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace mitten {

using NamedValues = std::map<std::string, std::string, std::less<>>;
using AgentSettingValue = std::variant<std::string, bool>;
using AgentSettings = std::map<std::string, AgentSettingValue, std::less<>>;

struct McpServer {
  std::string name;
  std::string type = "stdio";
  std::string command;
  std::vector<std::string> args;
  NamedValues env;
  std::string url;
  NamedValues headers;
};

struct PromptSnippetReference {
  std::filesystem::path directory;
  std::string name;
};

struct SessionOptions {
  std::vector<McpServer> mcp_servers;
  std::string system_prompt{};
  std::vector<std::string> additional_directories{};
  AgentSettings agent_settings{};
  std::optional<PromptSnippetReference> system_prompt_snippet{};
};

enum class ConnectionMode { Shared, PerSession };

using AgentIdentity = std::variant<std::string, std::vector<std::string>>;

struct AgentCommand {
  std::vector<std::string> argv;
  NamedValues env;
  SessionOptions session{};
  std::optional<std::string> preset_name{};
  ConnectionMode connection_mode = ConnectionMode::Shared;

  AgentIdentity identity() const { return preset_name ? AgentIdentity{*preset_name} : AgentIdentity{argv}; }
  bool allows_terminal_auth() const;
};

enum class SpinnerType { Braille, Line, Circle };
enum class TranscriptDetailLevel { Expanded, Collapsed, Compact };

struct ExternalOpener {
  std::vector<std::string> command;
  bool terminal = false;
};

struct AppSettings {
  SpinnerType spinner_type = SpinnerType::Braille;
  TranscriptDetailLevel transcript_detail_level = TranscriptDetailLevel::Collapsed;
  int acp_version = 1;
  bool prompt_history = true;
  bool always_confirm_quit = false;
  bool vi_mode = false;
  std::vector<std::string> editor{};
  std::vector<std::string> pager{};
  std::vector<std::string> open_url_command{};
  std::map<std::string, ExternalOpener, std::less<>> file_openers{};
  std::map<std::string, ExternalOpener, std::less<>> launchers{};
  std::optional<ExternalOpener> directory_opener{};
  std::vector<std::string> clipboard_command{};

  const ExternalOpener* file_opener(const std::filesystem::path& path) const;
};

std::expected<std::filesystem::path, std::string> agent_config_directory();
std::expected<AppSettings, std::string> load_app_settings(const std::filesystem::path& directory);
std::expected<AgentCommand, std::string> load_agent_preset(const std::filesystem::path& directory,
                                                           std::string_view name);

}  // namespace mitten
