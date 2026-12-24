#include "link_openers.hpp"

#include <fcntl.h>
#include <signal.h>

#include <mutex>
#include <thread>
#include <utility>

#include "process_spawn.hpp"

namespace mitten {

std::vector<std::string> desktop_open_command(std::span<const std::string> configured, std::string target) {
#if defined(__APPLE__)
  constexpr auto DEFAULT_OPENER = "/usr/bin/open";
#else
  constexpr auto DEFAULT_OPENER = "/usr/bin/xdg-open";
#endif
  std::vector<std::string> command(configured.begin(), configured.end());
  if (command.empty()) command.emplace_back(DEFAULT_OPENER);
  command.push_back(std::move(target));
  return command;
}

struct BackgroundOpeners::State {
  explicit State(std::function<void()> callback) : wake(std::move(callback)) {}

  std::mutex mutex;
  std::function<void()> wake;
  std::size_t active = 0;
  std::vector<Failure> failures;
};

BackgroundOpeners::BackgroundOpeners(std::function<void()> wake) : state_(std::make_shared<State>(std::move(wake))) {}

BackgroundOpeners::~BackgroundOpeners() {
  // Desktop launchers may outlive the TUI. Disarm the callback before its owner goes away.
  std::lock_guard lock(state_->mutex);
  state_->wake = {};
}

std::expected<void, std::string> BackgroundOpeners::open(AgentCommand command, std::string_view cwd,
                                                        std::uint64_t operation) {
  using namespace process;
  constexpr std::size_t MAX_OPENERS = 32;
  std::lock_guard lock(state_->mutex);
  if (state_->active == MAX_OPENERS) return std::unexpected("Too many external openers are running.");
  try {
    SpawnOptions options;
    const std::string directory(cwd);
    if (!directory.empty()) {
      check_error(posix_spawn_file_actions_addchdir_np(&options.files, directory.c_str()), "Set opener directory");
    }
    for (const int fd : {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO}) {
      const auto mode = fd == STDIN_FILENO ? O_RDONLY : O_WRONLY;
      check_error(posix_spawn_file_actions_addopen(&options.files, fd, "/dev/null", mode, 0),
                  "Redirect opener terminal I/O");
    }
    options.set_flags(POSIX_SPAWN_SETSID);
    const auto pid = options.spawn(command);
    try {
      std::thread([state = state_, pid, operation] {
        int status = 0;
        pid_t result;
        do {
          result = waitpid(pid, &status, 0);
        } while (result < 0 && errno == EINTR);
        const std::string error = result < 0 ? "Could not wait for external opener."
                                : WIFEXITED(status) && WEXITSTATUS(status) == 0 ? std::string{}
                                : "External opener failed (" + process_status(status) + ").";
        std::lock_guard lock(state->mutex);
        --state->active;
        if (!error.empty() && state->wake) {
          state->failures.push_back({operation, error});
          state->wake();
        }
      }).detach();
      ++state_->active;
    } catch (...) {
      kill(-pid, SIGKILL);
      while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
      throw;
    }
    return {};
  } catch (const std::system_error& error) {
    return std::unexpected("External opener: " + std::string(error.what()));
  }
}

std::vector<BackgroundOpeners::Failure> BackgroundOpeners::take_failures() {
  std::lock_guard lock(state_->mutex);
  return std::exchange(state_->failures, {});
}

}  // namespace mitten
