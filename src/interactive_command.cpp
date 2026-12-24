#include "interactive_command.hpp"

#include <signal.h>

#include <atomic>
#include <chrono>
#include <thread>

#include "process_spawn.hpp"

namespace mitten {
namespace {

using namespace process;
using namespace std::chrono_literals;

static_assert(std::atomic<bool>::is_always_lock_free);
std::atomic<bool> interactive_interrupted = false;

void remember_interrupt(int) { interactive_interrupted.store(true, std::memory_order_relaxed); }

class InteractiveSignal {
public:
  explicit InteractiveSignal(int signum) : signum_(signum) {
    struct sigaction action{};
    action.sa_handler = remember_interrupt;
    sigemptyset(&action.sa_mask);
    check_syscall(sigaction(signum, &action, &previous_), "Handle interactive command interruption");
  }
  ~InteractiveSignal() { sigaction(signum_, &previous_, nullptr); }
  InteractiveSignal(const InteractiveSignal&) = delete;
  InteractiveSignal& operator=(const InteractiveSignal&) = delete;

private:
  int signum_;
  struct sigaction previous_{};
};

}  // namespace

std::expected<void, std::string> run_interactive_command(AgentCommand command, std::string_view action,
                                                         const std::function<void()>& on_wait, std::string_view cwd) {
  try {
    SpawnOptions options;
    for (const int fd : {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO}) {
      check_error(posix_spawn_file_actions_adddup2(&options.files, fd, fd), "Inherit terminal descriptor");
    }
    const std::string directory(cwd);
    if (!directory.empty()) {
      check_error(posix_spawn_file_actions_addchdir_np(&options.files, directory.c_str()),
                  "Set interactive command directory");
    }
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGQUIT);
    check_error(posix_spawnattr_setsigdefault(&options.attributes, &signals), "Set interactive command signals");
    options.set_flags(POSIX_SPAWN_SETSIGDEF);

    interactive_interrupted.store(false, std::memory_order_relaxed);
    const InteractiveSignal interrupt(SIGINT);
    const InteractiveSignal quit(SIGQUIT);
    // The child shares Mitten's foreground process group, so terminal signals reach both.
    const auto pid = options.spawn(command);
    int status = 0;
    for (;;) {
      const auto result = waitpid(pid, &status, on_wait ? WNOHANG : 0);
      if (result == pid) break;
      if (result == 0) {
        on_wait();
        std::this_thread::sleep_for(20ms);
      } else if (errno != EINTR) {
        check_error(errno, "Wait for interactive command");
      }
    }
    if (interactive_interrupted.load(std::memory_order_relaxed)) {
      return std::unexpected(std::string(action) + " cancelled.");
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
      return std::unexpected(std::string(action) + " failed (" + process_status(status) + ").");
    }
    return {};
  } catch (const std::system_error& error) {
    return std::unexpected(error.what());
  }
}

}  // namespace mitten
