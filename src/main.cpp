#include <unistd.h>

#include <cli/argument.hh>
#include <cli/parser.hh>
#include <filesystem>
#include <iostream>

#include "tui.hpp"

namespace {

struct Args {
  cli::Description description{"Interactive ACP v1 client. Use mitten -- AGENT [ARG ...]."};
  cli::Help<> help{{.help = "Show help"}};
  cli::Positional<std::string, cli::nargs::one_or_more> agent{
      {.help = "Agent command and arguments", .presence = cli::required}};
};

}  // namespace

int main(int argc, char** argv) {
  auto args = cli::parse_or_exit<Args>(argc, argv);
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

  return mitten::run_tui(args.agent.value(), cwd.string());
}
