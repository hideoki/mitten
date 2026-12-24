#include <pthread.h>
#include <signal.h>
#include <unistd.h>

#include <algorithm>
#include <cli/argument.hh>
#include <cli/parser.hh>
#include <filesystem>
#include <iostream>
#include <iterator>

#include "build_info.hpp"
#include "prompt_file.hpp"
#include "tui.hpp"
#include "working_directory.hpp"

namespace {

constexpr auto PRINT_BUILD_INFO = cli::action::custom<[](cli::ActionCtx<>, auto input) {
  if (input) std::cout << mitten::build_info() << '\n';
  return input;
}>;

struct Args {
  cli::Description description{"Interactive ACP client. Use mitten -- AGENT [ARG ...] or mitten PRESET."};
  cli::Help<> help{{.help = "Show help"}};
  cli::Arg<"build-info", PRINT_BUILD_INFO | cli::action::exit_success, cli::nargs::none> build_info{
      {.help = "Show build information"}};
  cli::Flag<"acp-v2"> acp_v2{{.help = "Try the ACP v2 preview for text conversations"}};
  cli::IntOption<"acp-version"> acp_version{{.help = "Override the configured ACP version (1 or 2)"}};
  cli::Flag<"no-prompt-history"> no_prompt_history{{.help = "Keep sent prompt history only in memory for this launch"}};
  cli::Flag<"vi"> vi{{.help = "Use vi editing for this launch"}};
  cli::ListOption<std::string, "add-dir", '\0', cli::nargs::one> add_dir{
      {.help = "Set an additional workspace root (repeat to supply multiple directories)"}};
  cli::Flag<"clear-add-dirs"> clear_add_dirs{{.help = "Explicitly use no additional workspace roots"}};
  cli::StringOption<"protocol-log"> protocol_log{{.help = "Append ACP traffic to a JSON Lines debug log"}};
  cli::StringOption<"resume"> resume{{.help = "Reopen an existing ACP session by ID"}};
  cli::StringOption<"prompt-file"> prompt_file{
      {.help = "Read an initial prompt from PATH and send it when the startup session is ready"}};
  cli::Positional<std::string, cli::nargs::one_or_more> agent{
      {.help = "Agent preset or command and arguments", .presence = cli::required}};
};

bool check_terminal() {
  if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
    std::cerr << "mitten requires an interactive terminal.\n";
    return false;
  }

  const auto group = getpgrp();
  for (const int fd : {STDIN_FILENO, STDOUT_FILENO}) {
    const auto foreground = tcgetpgrp(fd);
    if (foreground == -1 || foreground == group) continue;

    // TOSTOP can stop background writes. Block SIGTTOU only for this diagnostic.
    sigset_t blocked, previous;
    sigemptyset(&blocked);
    sigaddset(&blocked, SIGTTOU);
    if (pthread_sigmask(SIG_BLOCK, &blocked, &previous) == 0) {
      std::cerr << "mitten requires the terminal foreground. Run it in the foreground.\n";
      pthread_sigmask(SIG_SETMASK, &previous, nullptr);
    }
    return false;
  }
  return true;
}

std::expected<mitten::AgentCommand, std::string> resolve_command(bool explicit_command, const std::vector<std::string>& args) {
  if (explicit_command) {
    if (args.front().empty()) {
      return std::unexpected("The agent command is empty.");
    }
    return mitten::AgentCommand{args, {}};
  }
  if (args.size() != 1) {
    return std::unexpected("Use mitten PRESET or mitten -- AGENT [ARG ...].");
  }
  return mitten::agent_config_directory().and_then(
      [&](const auto& directory) { return mitten::load_agent_preset(directory, args[0]); });
}

}  // namespace

int main(int argc, char** argv) {
  auto args = cli::parse_or_exit<Args>(argc, argv);
  if (args.add_dir.provided() && args.clear_add_dirs.value()) {
    std::cerr << "--clear-add-dirs conflicts with --add-dir.\n";
    return 1;
  }
  if (args.resume.provided() && args.resume.value().empty()) {
    std::cerr << "--resume requires a non-empty session ID.\n";
    return 1;
  }
  if (args.prompt_file.provided() && args.prompt_file.value().empty()) {
    std::cerr << "--prompt-file requires a non-empty path.\n";
    return 1;
  }
  if (args.protocol_log.provided() && args.protocol_log.value().empty()) {
    std::cerr << "--protocol-log requires a non-empty filename.\n";
    return 1;
  }
  if (args.acp_version.provided()) {
    if (args.acp_version.value() != 1 && args.acp_version.value() != 2) {
      std::cerr << "--acp-version requires 1 or 2.\n";
      return 1;
    }
    if (args.acp_v2.value() && args.acp_version.value() == 1) {
      std::cerr << "--acp-v2 conflicts with --acp-version 1.\n";
      return 1;
    }
  }

  if (!check_terminal()) return 1;

  mitten::AppSettings settings;
  if (const auto directory = mitten::agent_config_directory()) {
    if (auto loaded = mitten::load_app_settings(*directory)) {
      settings = std::move(*loaded);
    } else {
      std::cerr << "mitten: " << loaded.error() << '\n';
    }
  }
  if (args.acp_version.provided()) {
    settings.acp_version = args.acp_version.value();
  } else if (args.acp_v2.value()) {
    settings.acp_version = 2;
  }
  if (args.vi.value()) settings.vi_mode = true;
  if (args.no_prompt_history.value()) settings.prompt_history = false;

  const auto end = argv + argc;
  const auto separator = std::find_if(argv + 1, end, [](std::string_view argument) { return argument == "--"; });
  const bool explicit_command = separator != end && end - separator - 1 == std::ssize(args.agent.value());
  auto load_command = [explicit_command, agent = std::move(args.agent.value())] {
    return resolve_command(explicit_command, agent);
  };
  auto command = load_command();
  if (!command) {
    std::cerr << command.error() << '\n';
    return 1;
  }

  std::error_code error;
  const auto cwd = std::filesystem::current_path(error);
  if (error) {
    std::cerr << "Could not get the working directory: " << error.message() << '\n';
    return 1;
  }

  std::optional<std::vector<std::string>> roots;
  if (args.add_dir.provided() || args.clear_add_dirs.value()) {
    auto resolved = mitten::resolve_workspace_roots(cwd.string(), args.add_dir.value());
    if (!resolved) {
      std::cerr << "mitten: " << resolved.error() << '\n';
      return 1;
    }
    roots = std::move(*resolved);
  }

  // Read the whole input before the agent starts so a failed read never leaves a half-started session.
  std::string startup_prompt;
  if (args.prompt_file.provided()) {
    auto prompt = mitten::read_prompt_file(args.prompt_file.value());
    if (!prompt) {
      std::cerr << "mitten: " << prompt.error() << '\n';
      return 1;
    }
    if (!mitten::blank_prompt(*prompt)) startup_prompt = std::move(*prompt);
  }
  return mitten::run_tui(std::move(*command), std::move(load_command), cwd.string(), std::move(args.resume.value()),
                         std::move(args.protocol_log.value()), std::move(settings), std::move(roots),
                         std::move(startup_prompt));
}
