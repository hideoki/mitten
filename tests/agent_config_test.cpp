#include "agent_config.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <fstream>
#include <iterator>

#include "keybindings.hpp"
#include "prompt_archive.hpp"

namespace mitten {
namespace {

TEST(AgentCommandTest, DeterminesTerminalAuthEligibilityFromTheExecutable) {
  AgentCommand command;
  EXPECT_FALSE(command.allows_terminal_auth());
  for (const auto* executable : {"/bin/sh", "/usr/bin/env", "python3.12"}) {
    command.argv = {executable, "agent"};
    EXPECT_FALSE(command.allows_terminal_auth()) << executable;
  }
  command.argv = {"/opt/agents/sh-agent", "python3"};
  EXPECT_TRUE(command.allows_terminal_auth());
}

class HomeDirectories : public testing::Test {
protected:
  void SetUp() override {
    for (const auto* name : {"HOME", "XDG_CONFIG_HOME", "XDG_STATE_HOME"}) {
      const auto* value = std::getenv(name);
      previous_.emplace_back(name, value ? std::optional<std::string>{value} : std::nullopt);
      unsetenv(name);
    }
  }

  void TearDown() override {
    for (const auto& [name, value] : previous_) {
      if (value) {
        setenv(name, value->c_str(), 1);
      } else {
        unsetenv(name);
      }
    }
  }

private:
  std::vector<std::pair<const char*, std::optional<std::string>>> previous_;
};

TEST_F(HomeDirectories, RequireAnAbsoluteHome) {
  for (const auto* home : {"", "relative/home"}) {
    setenv("HOME", home, 1);
    EXPECT_FALSE(agent_config_directory()) << home;
    EXPECT_FALSE(prompt_state_directory()) << home;
  }
  setenv("HOME", "/home/test", 1);
  EXPECT_EQ(agent_config_directory(), std::filesystem::path("/home/test/.config/mitten"));
  EXPECT_EQ(prompt_state_directory(), std::filesystem::path("/home/test/.local/state/mitten"));
}

class AgentConfig : public testing::Test {
protected:
  void SetUp() override {
    auto path = (std::filesystem::temp_directory_path() / "mitten-config.XXXXXX").string();
    ASSERT_NE(mkdtemp(path.data()), nullptr);
    directory = path;
  }

  void TearDown() override {
    std::error_code error;
    std::filesystem::remove_all(directory, error);
  }

  void write(std::string_view contents, std::string_view filename = "config.json") {
    std::ofstream(directory / filename) << contents;
  }

  std::filesystem::path directory;
};

TEST_F(AgentConfig, CreatesAConfigWithOnlyTheDefaultSpinner) {
  const auto config_dir = directory / ".config" / "mitten";
  const auto settings = load_app_settings(config_dir);
  ASSERT_TRUE(settings) << settings.error();
  EXPECT_EQ(settings->spinner_type, SpinnerType::Braille);
  EXPECT_EQ(settings->acp_version, 1);
  EXPECT_FALSE(settings->always_confirm_quit);

  std::ifstream file(config_dir / "config.yml");
  ASSERT_TRUE(file);
  const std::string contents{std::istreambuf_iterator<char>(file), {}};
  EXPECT_EQ(contents, "spinner-type: braille\n");
}

TEST_F(AgentConfig, ReadsTheAcpVersionAlongsideOtherSettings) {
  write("acp-version: 2\nspinner-type: line\n", "config.yml");
  const auto settings = load_app_settings(directory);
  ASSERT_TRUE(settings) << settings.error();
  EXPECT_EQ(settings->acp_version, 2);
  EXPECT_EQ(settings->spinner_type, SpinnerType::Line);

  write("acp-version: 3\n", "config.yml");
  const auto invalid = load_app_settings(directory);
  ASSERT_FALSE(invalid);
  EXPECT_TRUE(invalid.error().contains("Invalid acp-version"));
}

TEST_F(AgentConfig, LoadsExternalCommandsAsExecutableNamesAndArgumentLists) {
  write(R"(
editor: "/path with spaces/editor"
pager: [less, -R, "", "two words"]
open-url-cmnd:
  - open
  - -a
  - "Example Browser"
)",
        "config.yml");
  const auto settings = load_app_settings(directory);
  ASSERT_TRUE(settings) << settings.error();
  EXPECT_EQ(settings->editor, (std::vector<std::string>{"/path with spaces/editor"}));
  EXPECT_EQ(settings->pager, (std::vector<std::string>{"less", "-R", "", "two words"}));
  EXPECT_EQ(settings->open_url_command, (std::vector<std::string>{"open", "-a", "Example Browser"}));
}

TEST_F(AgentConfig, RejectsInvalidExternalCommands) {
  for (const auto [yaml, key] : {std::pair{"editor: []", "editor"}, std::pair{"pager: ['', -R]", "pager"},
                                 std::pair{R"(open-url-cmnd: [open, "invalid\0arg"])", "open-url-cmnd"}}) {
    SCOPED_TRACE(key);
    write(yaml, "config.yml");
    const auto settings = load_app_settings(directory);
    ASSERT_FALSE(settings);
    EXPECT_TRUE(settings.error().contains(key));
  }
}

TEST_F(AgentConfig, LoadsFileAndDirectoryOpenersWithCaseInsensitiveExtensions) {
  write(R"(
file-openers:
  - extensions: [png, .JPEG]
    command: [viewer, --preview]
  - extensions: [pdf]
    command: reader
    terminal: true
directory-opener:
  command: file-manager
)", "config.yml");
  const auto settings = load_app_settings(directory);
  ASSERT_TRUE(settings) << settings.error();
  const auto* image = settings->file_opener("site/header.JpEg");
  ASSERT_NE(image, nullptr);
  EXPECT_EQ(image->command, (std::vector<std::string>{"viewer", "--preview"}));
  EXPECT_FALSE(image->terminal);
  const auto* pdf = settings->file_opener("manual.PDF");
  ASSERT_NE(pdf, nullptr);
  EXPECT_TRUE(pdf->terminal);
  EXPECT_EQ(settings->file_opener("readme.txt"), nullptr);
  ASSERT_TRUE(settings->directory_opener);
  EXPECT_EQ(settings->directory_opener->command, (std::vector<std::string>{"file-manager"}));
}

TEST_F(AgentConfig, LoadsNamedLaunchersWithoutSplittingArguments) {
  write(R"(
launchers:
  files:
    command: [viewer, "--root={{_cwd}}", "two words"]
  files-here:
    command: browser
    terminal: true
)",
        "config.yml");
  const auto settings = load_app_settings(directory);
  ASSERT_TRUE(settings) << settings.error();
  const auto& files = settings->launchers.at("files");
  EXPECT_FALSE(files.terminal);
  EXPECT_EQ(files.command, (std::vector<std::string>{"viewer", "--root={{_cwd}}", "two words"}));
  EXPECT_TRUE(settings->launchers.at("files-here").terminal);
  EXPECT_EQ(settings->launchers.at("files-here").command, (std::vector<std::string>{"browser"}));
}

TEST_F(AgentConfig, RejectsMissingAndDuplicateOpenerRules) {
  for (const auto yaml : {
           "file-openers: [{extensions: [png]}]",
           "file-openers: [{extensions: [png, .PNG], command: viewer}]",
           "file-openers: [{extensions: [a/b], command: viewer}]",
           "directory-opener: {command: []}",
           "launchers: {bad: {command: []}}",
           "launchers: {bad: {terminal: true}}",
           "launchers: {'two words': {command: viewer}}",
           "launchers: {bad: {command: '{{_model_name}}'}}",
       }) {
    SCOPED_TRACE(yaml);
    write(yaml, "config.yml");
    EXPECT_FALSE(load_app_settings(directory));
  }
}

TEST_F(AgentConfig, ReadsSpinnerTypesAlongsideAgentPresets) {
  for (const auto [name, type] : {std::pair{"braille", SpinnerType::Braille}, std::pair{"line", SpinnerType::Line},
                                  std::pair{"circle", SpinnerType::Circle}}) {
    SCOPED_TRACE(name);
    write("spinner-type: " + std::string(name) + "\nagents: {demo: {command: example-agent}}\n", "config.yml");
    const auto settings = load_app_settings(directory);
    ASSERT_TRUE(settings) << settings.error();
    EXPECT_EQ(settings->spinner_type, type);
    const auto preset = load_agent_preset(directory, "demo");
    ASSERT_TRUE(preset) << preset.error();
    EXPECT_EQ(preset->argv, (std::vector<std::string>{"example-agent"}));
  }
}

TEST_F(AgentConfig, KeepsAnExistingConfigWithNoSpinnerSetting) {
  const std::string expected = "# Existing presets\nagents: {demo: {command: example-agent}}\n";
  write(expected, "config.yml");
  const auto settings = load_app_settings(directory);
  ASSERT_TRUE(settings) << settings.error();
  EXPECT_EQ(settings->spinner_type, SpinnerType::Braille);
  std::ifstream file(directory / "config.yml");
  ASSERT_TRUE(file);
  const std::string contents{std::istreambuf_iterator<char>(file), {}};
  EXPECT_EQ(contents, expected);
}

TEST_F(AgentConfig, ReportsInvalidSpinnerValuesWithoutEchoingThem) {
  write("spinner-type: private fixture value\nagents: {demo: {command: example-agent}}\n", "config.yml");
  const auto settings = load_app_settings(directory);
  ASSERT_FALSE(settings);
  EXPECT_TRUE(settings.error().contains("Invalid spinner-type"));
  EXPECT_FALSE(settings.error().contains("private fixture value"));
  EXPECT_TRUE(load_agent_preset(directory, "demo"));
}

TEST_F(AgentConfig, ParsesConnectionModesAndRejectsInvalidValues) {
  write(R"(
agents:
  default:
    command: example-agent
  shared:
    command: example-agent
    connection-mode: shared
  dedicated:
    command: example-agent
    connection-mode: per-session
  invalid:
    command: example-agent
    connection-mode: automatic
)",
        "config.yml");
  for (const auto name : {"default", "shared"}) {
    auto command = load_agent_preset(directory, name);
    ASSERT_TRUE(command);
    EXPECT_EQ(command->connection_mode, ConnectionMode::Shared);
  }
  auto dedicated = load_agent_preset(directory, "dedicated");
  ASSERT_TRUE(dedicated);
  EXPECT_EQ(dedicated->connection_mode, ConnectionMode::PerSession);
  const auto invalid = load_agent_preset(directory, "invalid");
  ASSERT_FALSE(invalid);
  EXPECT_NE(invalid.error().find("connection-mode"), std::string::npos);
}

TEST_F(AgentConfig, UsesDefaultKeybindingsWithoutAFile) {
  const auto bindings = tui::load_keybindings(directory);
  ASSERT_TRUE(bindings) << bindings.error();
  EXPECT_EQ(bindings->at("C-g"), tui::ESCAPE_BINDING);
  EXPECT_FALSE(bindings->contains("C-x b"));
  EXPECT_FALSE(bindings->contains("C-x C-f"));
  EXPECT_FALSE(bindings->contains("C-x C-b"));
  EXPECT_FALSE(bindings->contains("C-x k"));
  EXPECT_FALSE(bindings->contains("C-x d"));
  EXPECT_EQ(bindings->at("C-x w"), "copy-reply");
  EXPECT_EQ(bindings->at("C-x C-w"), "copy-code");
  EXPECT_EQ(bindings->at("C-x u"), "tools");
  EXPECT_EQ(bindings->at("C-x l"), "links");
  EXPECT_EQ(bindings->at("C-x t"), "toggle-details");
  EXPECT_FALSE(bindings->contains("C-x c"));
  EXPECT_EQ(bindings->at("C-x C-e"), "edit-prompt");
  EXPECT_EQ(bindings->at("C-x C-c"), "quit");
  EXPECT_EQ(bindings->at("C-c C-c"), "cancel");
  EXPECT_EQ(bindings->at("C-c b"), "switch-session");
  EXPECT_EQ(bindings->at("C-c k"), "close-session");
  EXPECT_EQ(bindings->at("C-c n"), "new-session");
  EXPECT_EQ(bindings->at("C-c o"), "new-session-with-options");
  EXPECT_EQ(bindings->at("C-c r"), "rename-session");
  EXPECT_EQ(bindings->at("C-c u"), "reopen-session");
  EXPECT_EQ(bindings->at("C-c c"), "session-settings");
  EXPECT_EQ(bindings->at("C-c m"), "cycle-mode");
  EXPECT_EQ(bindings->at("C-c p"), tui::SELECT_MODEL_BINDING);
  EXPECT_EQ(bindings->at("C-r"), tui::HISTORY_SEARCH_BINDING);
  EXPECT_EQ(bindings->at("Shift-Tab"), "cycle-all-details");
  EXPECT_EQ(bindings->at("M-p"), tui::TRANSCRIPT_PAGE_UP_BINDING);
  EXPECT_EQ(bindings->at("M-v"), tui::TRANSCRIPT_PAGE_DOWN_BINDING);
  EXPECT_EQ(bindings->at("C-v"), tui::TRANSCRIPT_PAGE_DOWN_BINDING);
}

TEST_F(AgentConfig, AddsReplacesAndRemovesKeybindings) {
  write(R"(
bindings:
  "F2": session-settings
  "M-s a": attach
  "C-c b": status
  "C-c c": ""
  "M-p": select-model
  "M-v": transcript-page-up
  "C-v": ""
)",
        "keybindings.yml");
  const auto bindings = tui::load_keybindings(directory);
  ASSERT_TRUE(bindings) << bindings.error();
  EXPECT_EQ(bindings->at("F2"), "session-settings");
  EXPECT_EQ(bindings->at("M-s a"), "attach");
  EXPECT_EQ(bindings->at("C-c b"), "status");
  EXPECT_FALSE(bindings->contains("C-x C-b"));
  EXPECT_FALSE(bindings->contains("C-c c"));
  EXPECT_EQ(bindings->at("M-p"), tui::SELECT_MODEL_BINDING);
  EXPECT_EQ(bindings->at("M-v"), tui::TRANSCRIPT_PAGE_UP_BINDING);
  EXPECT_FALSE(bindings->contains("C-v"));
}

TEST_F(AgentConfig, LoadsKeybindingArguments) {
  write(R"(
bindings:
  "C-x g": launcher git
  "F2": "attach \t notes for review.md"
  "F3": "launcher "
)",
        "keybindings.yml");
  const auto bindings = tui::load_keybindings(directory);
  ASSERT_TRUE(bindings) << bindings.error();
  EXPECT_EQ(bindings->at("C-x g"), "launcher git");
  EXPECT_EQ(bindings->at("F2"), "attach notes for review.md");
  EXPECT_EQ(bindings->at("F3"), "launcher");
}

TEST_F(AgentConfig, AcceptsLegacySessionSettingsKeybindings) {
  write("bindings: {F2: config}", "keybindings.yml");
  const auto bindings = tui::load_keybindings(directory);
  ASSERT_TRUE(bindings) << bindings.error();
  EXPECT_EQ(bindings->at("F2"), "session-settings");
}

TEST_F(AgentConfig, PreservesExistingSinglesAndChordsOnNewShortcutKeys) {
  write("bindings: {C-r: status}", "keybindings.yml");
  auto bindings = tui::load_keybindings(directory);
  ASSERT_TRUE(bindings) << bindings.error();
  EXPECT_EQ(bindings->at("C-r"), "status");

  write(R"(
bindings:
  "C-r s": status
  "F2": search-history
)",
        "keybindings.yml");
  bindings = tui::load_keybindings(directory);
  ASSERT_TRUE(bindings) << bindings.error();
  EXPECT_FALSE(bindings->contains("C-r"));
  EXPECT_EQ(bindings->at("C-r s"), "status");
  EXPECT_EQ(bindings->at("F2"), tui::HISTORY_SEARCH_BINDING);

  write(R"(bindings: {C-r: ""})", "keybindings.yml");
  bindings = tui::load_keybindings(directory);
  ASSERT_TRUE(bindings) << bindings.error();
  EXPECT_FALSE(bindings->contains("C-r"));
}

TEST_F(AgentConfig, RebindsEscapeAndCanRemoveTheDefaultAlias) {
  write(R"(
bindings:
  "C-g": ""
  "F2": escape
  "M-s q": escape
)",
        "keybindings.yml");
  const auto bindings = tui::load_keybindings(directory);
  ASSERT_TRUE(bindings) << bindings.error();
  EXPECT_FALSE(bindings->contains("C-g"));
  EXPECT_EQ(bindings->at("F2"), tui::ESCAPE_BINDING);
  EXPECT_EQ(bindings->at("M-s q"), tui::ESCAPE_BINDING);

  write("bindings: {C-g: escape}", "keybindings.yml");
  const auto defaults = tui::load_keybindings(directory);
  ASSERT_TRUE(defaults) << defaults.error();
  EXPECT_EQ(defaults->at("C-g"), tui::ESCAPE_BINDING);
}

TEST_F(AgentConfig, CustomizesSessionSettingShortcuts) {
  write(R"(
bindings:
  "Shift-Tab": ""
  "C-x c": session-settings
  "F2 Shift-Tab": cycle-mode
  "M-p p": select-model
  "M-v v": transcript-page-down
)",
        "keybindings.yml");
  const auto bindings = tui::load_keybindings(directory);
  ASSERT_TRUE(bindings) << bindings.error();
  EXPECT_FALSE(bindings->contains("Shift-Tab"));
  EXPECT_FALSE(bindings->contains("M-p"));
  EXPECT_EQ(bindings->at("C-x c"), "session-settings");
  EXPECT_EQ(bindings->at("F2 Shift-Tab"), "cycle-mode");
  EXPECT_EQ(bindings->at("M-p p"), tui::SELECT_MODEL_BINDING);
  EXPECT_FALSE(bindings->contains("M-v"));
  EXPECT_EQ(bindings->at("M-v v"), tui::TRANSCRIPT_PAGE_DOWN_BINDING);
}

TEST_F(AgentConfig, LoadsAndValidatesTheInitialTranscriptDetailLevel) {
  auto settings = load_app_settings(directory);
  ASSERT_TRUE(settings) << settings.error();
  EXPECT_EQ(settings->transcript_detail_level, TranscriptDetailLevel::Collapsed);
  for (const auto& [value, level] :
       {std::pair{"collapsed", TranscriptDetailLevel::Collapsed},
        std::pair{"expanded", TranscriptDetailLevel::Expanded}, std::pair{"compact", TranscriptDetailLevel::Compact}}) {
    write("transcript-detail-level: " + std::string(value), "config.yml");
    settings = load_app_settings(directory);
    ASSERT_TRUE(settings) << settings.error();
    EXPECT_EQ(settings->transcript_detail_level, level);
  }
  write(R"({"agents":{"example":{"command":"example-agent"}}})", "config.json");
  EXPECT_TRUE(load_agent_preset(directory, "example"));

  write("transcript-detail-level: unknown", "config.yml");
  settings = load_app_settings(directory);
  ASSERT_FALSE(settings);
  EXPECT_NE(settings.error().find("Invalid transcript-detail-level"), std::string::npos);
}

TEST_F(AgentConfig, CustomizesControlCPrefixBindings) {
  write(R"(
bindings:
  "C-c C-c": ""
  "C-c p": help
  "C-c s": status
  "F4": cancel
)",
        "keybindings.yml");
  const auto bindings = tui::load_keybindings(directory);
  ASSERT_TRUE(bindings) << bindings.error();
  EXPECT_FALSE(bindings->contains("C-c C-c"));
  EXPECT_EQ(bindings->at("C-c p"), "help");
  EXPECT_EQ(bindings->at("C-c s"), "status");
  EXPECT_EQ(bindings->at("F4"), "cancel");
}

TEST_F(AgentConfig, RejectsInvalidKeybindingFiles) {
  for (const auto yaml : {
           "bindings: [",
           "bindings: {F2: made-up-command}",
           "bindings: {F2: made-up-command git}",
           "bindings: {F2: status now}",
           "bindings: {F2: escape now}",
           "bindings: {F2: redraw now}",
           "bindings: {C-x: session-settings}",
           "bindings: {C-a: session-settings}",
           "bindings: {C-c: session-settings}",
           "bindings: {C-g: session-settings}",
           "bindings: {M-x: session-settings}",
           "bindings: {'b c': session-settings}",
           "bindings: {'F2 a b': session-settings}",
           "bindings: {'F2 C-g': session-settings}",
       }) {
    SCOPED_TRACE(yaml);
    write(yaml, "keybindings.yml");
    EXPECT_FALSE(tui::load_keybindings(directory));
  }
}

TEST_F(AgentConfig, LoadsLegacyJson) {
  write(
      R"({"agents":{"demo":{"command":"/path with spaces/agent","args":["--stdio","with spaces",""],"env":{"KEY":"a=b"}}}})");
  const auto preset = load_agent_preset(directory, "demo");
  ASSERT_TRUE(preset) << preset.error();
  EXPECT_EQ(preset->argv, (std::vector<std::string>{"/path with spaces/agent", "--stdio", "with spaces", ""}));
  EXPECT_EQ(preset->env.at("KEY"), "a=b");
}

TEST_F(AgentConfig, KeepsLegacyPresetsAfterCreatingTheConfigYml) {
  write(R"({"agents":{"demo":{"command":"json-agent"}}})");
  const auto settings = load_app_settings(directory);
  ASSERT_TRUE(settings) << settings.error();
  const auto json_preset = load_agent_preset(directory, "demo");
  ASSERT_TRUE(json_preset) << json_preset.error();
  EXPECT_EQ(json_preset->argv, (std::vector<std::string>{"json-agent"}));

  write("acp-version: 2\n", "config.yml");
  const auto version_only = load_agent_preset(directory, "demo");
  ASSERT_TRUE(version_only) << version_only.error();
  EXPECT_EQ(version_only->argv, (std::vector<std::string>{"json-agent"}));

  write("editor: vi\n", "config.yml");
  const auto editor_only = load_agent_preset(directory, "demo");
  ASSERT_TRUE(editor_only) << editor_only.error();
  EXPECT_EQ(editor_only->argv, (std::vector<std::string>{"json-agent"}));

  write("agents: {demo: {command: yaml-agent}}\n", "config.yaml");
  const auto yaml_preset = load_agent_preset(directory, "demo");
  ASSERT_TRUE(yaml_preset) << yaml_preset.error();
  EXPECT_EQ(yaml_preset->argv, (std::vector<std::string>{"yaml-agent"}));
}

TEST_F(AgentConfig, LoadsAlwaysConfirmQuitAndKeepsLegacyPresets) {
  write(R"({"agents":{"demo":{"command":"json-agent"}}})");
  for (const bool enabled : {true, false}) {
    SCOPED_TRACE(enabled);
    write(enabled ? "always-confirm-quit: true\n" : "always-confirm-quit: false\n", "config.yml");
    const auto settings = load_app_settings(directory);
    ASSERT_TRUE(settings) << settings.error();
    EXPECT_EQ(settings->always_confirm_quit, enabled);

    const auto preset = load_agent_preset(directory, "demo");
    ASSERT_TRUE(preset) << preset.error();
    EXPECT_EQ(preset->argv, (std::vector<std::string>{"json-agent"}));
  }
}

TEST_F(AgentConfig, LoadsYamlWithCommentsArgumentsAndEnvironment) {
  write(R"(
# Preset for the fixture agent
agents:
  demo:
    command: /path with spaces/agent
    args:
      - --stdio
      - "with spaces: # literal"
      - "" # An empty argument
    env:
      KEY: 'a=b # value'
      FLAG: "1"
)",
        "config.yaml");
  const auto preset = load_agent_preset(directory, "demo");
  ASSERT_TRUE(preset) << preset.error();
  EXPECT_EQ(preset->argv,
            (std::vector<std::string>{"/path with spaces/agent", "--stdio", "with spaces: # literal", ""}));
  EXPECT_EQ(preset->env.at("KEY"), "a=b # value");
  EXPECT_EQ(preset->env.at("FLAG"), "1");
}

TEST_F(AgentConfig, LoadsPresetAgentSettingsWithTypedValues) {
  write(R"(
acp-version: 2
agents:
  demo:
    command: example-agent
    agent-settings:
      model: example-model
      reasoning_effort: high
      fast-mode: true
      literal: "false"
  other:
    command: other-agent
)",
        "config.yml");
  const auto preset = load_agent_preset(directory, "demo");
  ASSERT_TRUE(preset) << preset.error();
  const auto& settings = preset->session.agent_settings;
  ASSERT_EQ(settings.size(), 4);
  EXPECT_EQ(settings.at("model"), AgentSettingValue{std::string("example-model")});
  EXPECT_EQ(settings.at("reasoning_effort"), AgentSettingValue{std::string("high")});
  EXPECT_EQ(settings.at("fast-mode"), AgentSettingValue{true});
  EXPECT_EQ(settings.at("literal"), AgentSettingValue{std::string("false")});
  const auto other = load_agent_preset(directory, "other");
  ASSERT_TRUE(other) << other.error();
  EXPECT_TRUE(other->session.agent_settings.empty());
}

TEST_F(AgentConfig, SelectsYamlBeforeYmlAndJson) {
  write(R"({"agents":{"demo":{"command":"json-agent"}}})");
  write("agents: {demo: {command: yml-agent}}\n", "config.yml");
  auto preset = load_agent_preset(directory, "demo");
  ASSERT_TRUE(preset) << preset.error();
  EXPECT_EQ(preset->argv, (std::vector<std::string>{"yml-agent"}));

  write("agents: {demo: {command: yaml-agent}}\n", "config.yaml");
  preset = load_agent_preset(directory, "demo");
  ASSERT_TRUE(preset) << preset.error();
  EXPECT_EQ(preset->argv, (std::vector<std::string>{"yaml-agent"}));
}

TEST_F(AgentConfig, ReadsMcpServersFromAYamlPreset) {
  write(R"(
agents:
  demo:
    command: example-agent
    mcp_servers:
      - name: local
        command: /some/path with spaces/server
        args: ["--stdio"]
        env: {FLAG: "one"}
      - name: remote
        type: http
        url: https://example.test/mcp
        headers: {X-Test: "two"}
)",
        "config.yaml");
  const auto preset = load_agent_preset(directory, "demo");
  ASSERT_TRUE(preset) << preset.error();
  const auto& servers = preset->session.mcp_servers;
  ASSERT_EQ(servers.size(), 2);
  EXPECT_EQ(servers[0].type, "stdio");
  EXPECT_EQ(servers[0].command, "/some/path with spaces/server");
  EXPECT_EQ(servers[0].env.at("FLAG"), "one");
  EXPECT_EQ(servers[1].type, "http");
  EXPECT_EQ(servers[1].headers.at("X-Test"), "two");
}

TEST_F(AgentConfig, ReadsMultilineSystemPromptFromYaml) {
  write(R"(
agents:
  demo:
    command: example-agent
    system_prompt: |-
      Use short answers.
      Show examples.
)",
        "config.yaml");
  const auto preset = load_agent_preset(directory, "demo");
  ASSERT_TRUE(preset) << preset.error();
  EXPECT_EQ(preset->session.system_prompt, "Use short answers.\nShow examples.");
}

TEST_F(AgentConfig, ReadsSystemPromptSnippetNamesWithoutOpeningTheFile) {
  write(R"({"agents":{"demo":{"command":"example","system_prompt_snippet":"code review"}}})");
  const auto preset = load_agent_preset(directory, "demo");
  ASSERT_TRUE(preset) << preset.error();
  ASSERT_TRUE(preset->session.system_prompt_snippet);
  EXPECT_EQ(preset->session.system_prompt_snippet->directory, directory / "prompts");
  EXPECT_EQ(preset->session.system_prompt_snippet->name, "code review");

  write(R"({"agents":{"demo":{"command":"example","system_prompt":"Literal","system_prompt_snippet":"review"}}})");
  const auto conflicting = load_agent_preset(directory, "demo");
  ASSERT_FALSE(conflicting);
  EXPECT_TRUE(conflicting.error().contains("cannot set both"));
}

TEST_F(AgentConfig, RejectsInvalidMcpPresetsWithoutPrintingValues) {
  for (
      const auto servers : {
          R"([{"name":"x","command":"relative"}])",
          R"([{"name":"x","command":"/a"},{"name":"x","command":"/b"}])",
          R"([{"name":"x","type":"http","url":"https://example.test","headers":{"X-Test":"private value\r\nOther: bad"}}])",
      }) {
    write(R"({"agents":{"demo":{"command":"example","mcp_servers":)" + std::string(servers) + "}}}");
    const auto preset = load_agent_preset(directory, "demo");
    ASSERT_FALSE(preset);
    EXPECT_NE(preset.error().find("MCP server"), std::string::npos);
    EXPECT_EQ(preset.error().find("private value"), std::string::npos);
  }
}

TEST_F(AgentConfig, RequiresAbsoluteAdditionalDirectories) {
  write(R"({"agents":{"demo":{"command":"example","additional_directories":["/shared","/with spaces"]}}})");
  const auto preset = load_agent_preset(directory, "demo");
  ASSERT_TRUE(preset) << preset.error();
  EXPECT_EQ(preset->session.additional_directories, (std::vector<std::string>{"/shared", "/with spaces"}));
  for (const auto path : {R"("relative")", R"("/nul\u0000path")"}) {
    write(R"({"agents":{"demo":{"command":"example","additional_directories":[)" + std::string(path) + "]}}}");
    const auto invalid = load_agent_preset(directory, "demo");
    ASSERT_FALSE(invalid);
    EXPECT_TRUE(invalid.error().contains("absolute additional_directories"));
  }
}

TEST_F(AgentConfig, ReportsInvalidYamlEvenWhenLegacyJsonExists) {
  write(R"({"agents":{"demo":{"command":"json-agent"}}})");
  for (const auto invalid : {
           "agents: {demo: {command: yaml-agent, args: [hidden fixture value}}\n",
           "agents: {demo: {command: yaml-agent, env: {BAD=KEY: hidden fixture value}}}\n",
           "agents: {demo: {command: yaml-agent, args: [\"hidden fixture value\\0\"]}}\n",
       }) {
    write(invalid, "config.yaml");
    const auto preset = load_agent_preset(directory, "demo");
    ASSERT_FALSE(preset);
    EXPECT_EQ(preset.error().find("hidden fixture value"), std::string::npos);
  }
}

TEST_F(AgentConfig, AllowsACommandOnlyAndReportsAnUnknownPreset) {
  write("agents:\n  demo:\n    command: my-agent\n", "config.yaml");
  const auto preset = load_agent_preset(directory, "demo");
  ASSERT_TRUE(preset) << preset.error();
  EXPECT_EQ(preset->argv, (std::vector<std::string>{"my-agent"}));
  EXPECT_TRUE(preset->env.empty());
  const auto missing = load_agent_preset(directory, "missing");
  ASSERT_FALSE(missing);
  EXPECT_NE(missing.error().find("Unknown agent preset"), std::string::npos);
}

TEST_F(AgentConfig, RejectsInvalidConfigWithoutIncludingItsContentInErrors) {
  for (const auto json : {
           R"({"agents":{"demo":{"command":""}}})",
           R"({"agents":{"demo":{"command":"agent","args":["arg\u0000end"]}}})",
           R"({"agents":{"demo":{"command":"agent","env":{"INVALID=KEY":"hidden fixture value"}}}})",
           R"({"agents":{"demo":{"command":"agent","env":{"KEY":"hidden fixture value"}}}} false)",
       }) {
    write(json);
    const auto preset = load_agent_preset(directory, "demo");
    ASSERT_FALSE(preset);
    EXPECT_EQ(preset.error().find("hidden fixture value"), std::string::npos);
  }
}

TEST_F(AgentConfig, SuggestsConfigYmlWhenNoPresetFileExists) {
  const auto preset = load_agent_preset(directory, "demo");
  ASSERT_FALSE(preset);
  EXPECT_TRUE(preset.error().contains((directory / "config.yml").string()));
}

}  // namespace
}  // namespace mitten
