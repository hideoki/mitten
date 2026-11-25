#include "browser.hpp"

#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

extern char** environ;

namespace mitten {

std::expected<void, std::string> open_browser(std::span<const std::string> opener, std::string url) {
#if defined(__APPLE__)
  constexpr auto DEFAULT_OPENER = "/usr/bin/open";
#else
  constexpr auto DEFAULT_OPENER = "/usr/bin/xdg-open";
#endif
  std::vector<std::string> command(opener.begin(), opener.end());
  if (command.empty()) command.emplace_back(DEFAULT_OPENER);
  command.push_back(std::move(url));
  std::vector<char*> args;
  args.reserve(command.size() + 1);
  for (auto& arg : command) args.push_back(arg.data());
  args.push_back(nullptr);

  posix_spawn_file_actions_t files;
  if (const auto error = posix_spawn_file_actions_init(&files)) {
    return std::unexpected("Could not prepare the browser launcher: " + std::generic_category().message(error));
  }
  int error = 0;
  for (const int fd : {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO}) {
    error = posix_spawn_file_actions_addopen(&files, fd, "/dev/null", fd == STDIN_FILENO ? O_RDONLY : O_WRONLY, 0);
    if (error) break;
  }
  pid_t pid{};
  if (!error) error = posix_spawnp(&pid, args.front(), &files, nullptr, args.data(), environ);
  posix_spawn_file_actions_destroy(&files);
  if (error) return std::unexpected("Could not start the browser launcher: " + std::generic_category().message(error));

  // Desktop launchers can stay alive while the browser runs.
  std::thread([pid] {
    while (waitpid(pid, nullptr, 0) == -1 && errno == EINTR) {
    }
  }).detach();
  return {};
}

}  // namespace mitten
