#include "clipboard.hpp"

#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>

#include <chrono>
#include <thread>
#include <utility>

#include "file_descriptor.hpp"
#include "process_spawn.hpp"

namespace mitten {

std::expected<void, std::string> copy_to_clipboard(std::vector<std::string> command, std::string_view text,
                                                  std::stop_token stop) {
  using namespace process;
  using namespace std::chrono_literals;
  if (command.empty()) {
#if defined(__APPLE__)
    command.emplace_back("/usr/bin/pbcopy");
#else
    return std::unexpected("Set clipboard-command in config.yml to copy transcript text.");
#endif
  }
  try {
    // The copy worker owns this thread. A child that exits early must not raise SIGPIPE in Mitten.
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGPIPE);
    check_error(pthread_sigmask(SIG_BLOCK, &signals, nullptr), "Block clipboard pipe signals");
    int ends[2];
    check_syscall(pipe(ends), "Create clipboard pipe");
    FileDescriptor input(ends[0]), output(ends[1]);
    check_syscall(fcntl(input.get(), F_SETFD, FD_CLOEXEC), "Set clipboard pipe close-on-exec");
    check_syscall(fcntl(output.get(), F_SETFD, FD_CLOEXEC), "Set clipboard pipe close-on-exec");
    check_syscall(fcntl(output.get(), F_SETFL, O_NONBLOCK), "Set clipboard pipe nonblocking");
    SpawnOptions options;
    check_error(posix_spawn_file_actions_adddup2(&options.files, input.get(), STDIN_FILENO), "Send clipboard input");
    for (const int fd : {STDOUT_FILENO, STDERR_FILENO}) {
      check_error(posix_spawn_file_actions_addopen(&options.files, fd, "/dev/null", O_WRONLY, 0),
                  "Redirect clipboard output");
    }
    sigemptyset(&signals);
    check_error(posix_spawnattr_setsigmask(&options.attributes, &signals), "Clear clipboard signal mask");
    options.set_flags(POSIX_SPAWN_SETSID | POSIX_SPAWN_SETSIGMASK);
    AgentCommand child{.argv = std::move(command), .env = {}};
    const auto pid = options.spawn(child);
    input.reset();
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    pollfd writable{output.get(), POLLOUT, 0};
    while (!text.empty() && !stop.stop_requested() && std::chrono::steady_clock::now() < deadline) {
      const int ready = poll(&writable, 1, 30);
      if (ready == 0 || (ready < 0 && errno == EINTR)) continue;
      if (ready < 0 || !(writable.revents & POLLOUT)) break;
      const auto sent = write(output.get(), text.data(), text.size());
      if (sent < 0 && (errno == EINTR || errno == EAGAIN)) continue;
      if (sent <= 0) break;
      text.remove_prefix(static_cast<std::size_t>(sent));
    }
    output.reset();

    int status = 0;
    while (!stop.stop_requested() && std::chrono::steady_clock::now() < deadline) {
      const auto ended = waitpid(pid, &status, WNOHANG);
      if (ended == pid) {
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
          return std::unexpected("Clipboard command failed (" + process_status(status) + ").");
        if (!text.empty()) return std::unexpected("Clipboard command did not read all the selected text.");
        return {};
      }
      if (ended < 0 && errno != EINTR) return std::unexpected("Could not wait for the clipboard command.");
      std::this_thread::sleep_for(15ms);
    }
    kill(-pid, SIGKILL);
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return std::unexpected("Clipboard command timed out.");
  } catch (const std::system_error& error) {
    return std::unexpected("Clipboard: " + std::string(error.what()));
  }
}

}  // namespace mitten
