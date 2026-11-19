#include <unistd.h>

#include <cli/argument.hh>
#include <cli/parser.hh>
#include <filesystem>
#include <iostream>

#include "tui.hpp"

namespace {

struct Args {
  cli::Description description{"Interactive ACP v1 client. Use mitten -- AGENT [ARG ...] or mitten PRESET."};
  cli::Help<> help{{.help = "Show help"}};
  cli::Positional<std::string, cli::nargs::one_or_more> agent{
      {.help = "Agent preset or command and arguments", .presence = cli::required}};
};

std::expected<mitten::AgentCommand, std::string> resolve_command(bool explicit_command, std::vector<std::string> args) {
  if (explicit_command) {
    if (args.front().empty()) {
      return std::unexpected("The agent command is empty.");
    }
    return mitten::AgentCommand{std::move(args), {}};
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
  auto command = resolve_command(argc > 1 && std::string_view(argv[1]) == "--", args.agent.value());
  if (!command) {
    std::cerr << command.error() << '\n';
    return 1;
  }

  if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
    std::cerr << "mitten requires an interactive terminal.\n";
    return 1;
  }

  std::error_code error;
  const auto cwd = std::filesystem::current_path(error);
  if (error) {
    std::cerr << "Could not get the working directory: " << error.message() << '\n';
    return 1;
  }

  return mitten::run_tui(std::move(*command), cwd.string());
}
