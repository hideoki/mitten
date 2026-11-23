#include "stdio_transport.hpp"

#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <system_error>
#include <utility>

extern char** environ;

namespace mitten {
namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
constexpr std::size_t MAX_MESSAGE = 8 * 1024 * 1024;
constexpr std::size_t MAX_QUEUED = 2 * MAX_MESSAGE;
constexpr std::size_t MAX_FRAMES = 8192;
constexpr std::size_t MAX_STDERR = 4096;
constexpr auto FINAL_OUTPUT_IDLE_TIMEOUT = 1s;

class FileDescriptor {
public:
  explicit FileDescriptor(int fd = -1) : fd_(fd) {}
  ~FileDescriptor() { reset(); }
  FileDescriptor(const FileDescriptor&) = delete;
  FileDescriptor& operator=(const FileDescriptor&) = delete;

  int get() const { return fd_; }
  void reset(int fd = -1) {
    if (fd_ != -1) {
      close(fd_);
    }
    fd_ = fd;
  }

private:
  int fd_;
};

void check_error(int error, const std::string& operation) {
  if (error != 0) {
    throw std::system_error(error, std::generic_category(), operation);
  }
}

void check_syscall(int result, const char* operation) {
  if (result == -1) {
    check_error(errno, operation);
  }
}

void log_frame(int fd, std::string_view prefix, std::string_view direction, std::string_view frame) {
  if (fd == -1 || frame.empty()) return;

  std::string record;
  record.reserve(prefix.size() + direction.size() + frame.size() + 1);
  record.append(prefix).append(direction).append(frame).push_back('\n');
  static std::mutex log_mutex;
  std::lock_guard lock(log_mutex);
  std::string_view remaining = record;
  while (!remaining.empty()) {
    const auto count = write(fd, remaining.data(), remaining.size());
    if (count == -1 && errno == EINTR) continue;
    if (count <= 0) check_error(count == 0 ? EIO : errno, "Write protocol log");
    remaining.remove_prefix(static_cast<std::size_t>(count));
  }
}

struct Pipe {
  FileDescriptor read_end;
  FileDescriptor write_end;

  Pipe() {
    int pair[2];
#if defined(__linux__)
    check_syscall(pipe2(pair, O_CLOEXEC), "Create agent pipe");
#else
    check_syscall(pipe(pair), "Create agent pipe");
#endif
    read_end.reset(pair[0]);
    write_end.reset(pair[1]);
#if !defined(__linux__)
    check_syscall(fcntl(pair[0], F_SETFD, FD_CLOEXEC), "Set close-on-exec");
    check_syscall(fcntl(pair[1], F_SETFD, FD_CLOEXEC), "Set close-on-exec");
#endif
  }
};

struct SpawnOptions {
  posix_spawn_file_actions_t files;
  posix_spawnattr_t attributes;

  SpawnOptions() {
    check_error(posix_spawn_file_actions_init(&files), "Initialize agent file actions");
    const int error = posix_spawnattr_init(&attributes);
    if (error != 0) {
      posix_spawn_file_actions_destroy(&files);
      check_error(error, "Initialize agent spawn attributes");
    }
  }

  ~SpawnOptions() {
    posix_spawn_file_actions_destroy(&files);
    posix_spawnattr_destroy(&attributes);
  }

  void set_flags(short flags) {
#if defined(__APPLE__)
    flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#elif defined(__linux__)
    check_error(posix_spawn_file_actions_addclosefrom_np(&files, STDERR_FILENO + 1),
                "Close inherited agent file descriptors");
#endif
    check_error(posix_spawnattr_setflags(&attributes, flags), "Set agent spawn flags");
  }

  pid_t spawn(AgentCommand& command) {
    std::vector<char*> argv;
    for (auto& arg : command.argv) argv.push_back(arg.data());
    argv.push_back(nullptr);

    std::vector<char*> env;
    std::vector<std::string> overrides;
    if (!command.env.empty()) {
      for (auto entry = environ; *entry; ++entry) {
        const std::string_view variable(*entry);
        if (!command.env.contains(variable.substr(0, variable.find('=')))) env.push_back(*entry);
      }
      overrides.reserve(command.env.size());
      for (const auto& [key, value] : command.env) {
        overrides.push_back(key + "=" + value);
        env.push_back(overrides.back().data());
      }
      env.push_back(nullptr);
    }

    pid_t pid = -1;
    check_error(posix_spawnp(&pid, argv.front(), &files, &attributes, argv.data(), env.empty() ? environ : env.data()),
                "Start " + command.argv.front());
    return pid;
  }
};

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

void make_nonblocking(const FileDescriptor& fd) {
  check_syscall(fcntl(fd.get(), F_SETFL, O_NONBLOCK), "Set nonblocking mode");
}

bool exited(pid_t pid) {
  siginfo_t info{};
  const int result = waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOHANG | WNOWAIT);
  return result == 0 && info.si_pid != 0;
}

struct AgentStderr {
  FileDescriptor& pipe;
  std::string tail;

  bool read_chunk() {
    std::array<char, 8192> bytes;
    const auto count = read(pipe.get(), bytes.data(), bytes.size());
    if (count > 0) {
      tail.append(bytes.data(), static_cast<std::size_t>(count));
      if (tail.size() > MAX_STDERR) tail.erase(0, tail.size() - MAX_STDERR);
      return true;
    }
    if (count == 0 || (errno != EAGAIN && errno != EINTR)) pipe.reset();
    return false;
  }
};

struct Child {
  pid_t pid;
  AgentStderr& errors;

  void wait_for_exit(std::chrono::milliseconds timeout) {
    const auto deadline = Clock::now() + timeout;
    while (!exited(pid) && Clock::now() < deadline) {
      pollfd fd{errors.pipe.get(), POLLIN, 0};
      if (poll(&fd, 1, 10) > 0) errors.read_chunk();
    }
  }

  int finish() {
    // Keep the group leader unreaped until after signaling its process group.
    wait_for_exit(150ms);
    kill(-pid, SIGTERM);
    wait_for_exit(250ms);
    kill(-pid, SIGKILL);
    int status = 0;
    while (waitpid(pid, &status, 0) == -1 && errno == EINTR) {
    }
    pid = -1;
    return status;
  }
  ~Child() {
    if (pid > 0) {
      finish();
    }
  }
};

std::string process_status(int status) {
  if (WIFEXITED(status)) {
    return "exit " + std::to_string(WEXITSTATUS(status));
  }
  if (WIFSIGNALED(status)) {
    return "signal " + std::to_string(WTERMSIG(status));
  }
  return "unknown exit status";
}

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

StdioTransport::StdioTransport(AgentCommand command, std::function<void()> wake_ui, std::string protocol_log_path,
                               std::uint64_t generation)
    : wake_ui_(std::move(wake_ui)),
      log_prefix_(generation ? "[" + std::to_string(generation) + "] " : std::string{}),
      worker_([this, command = std::move(command), path = std::move(protocol_log_path)](std::stop_token stop) mutable {
        try {
          run(stop, std::move(command), path);
        } catch (const std::system_error& error) {
          stop_sending();
          report_disconnect(error.what());
        }
      }) {}

StdioTransport::~StdioTransport() = default;

bool StdioTransport::send(std::string message) {
  std::lock_guard lock(mutex_);
  if (!accepting_writes_ || message.size() > MAX_MESSAGE || outgoing_.size() >= MAX_FRAMES ||
      outgoing_bytes_ + message.size() + 1 > MAX_QUEUED) {
    return false;
  }
  message.push_back('\n');
  outgoing_bytes_ += message.size();
  outgoing_.push_back(std::move(message));
  return true;
}

StdioTransport::Batch StdioTransport::drain(std::size_t limit) {
  std::lock_guard lock(mutex_);
  if (incoming_.messages.size() <= limit) {
    incoming_bytes_ = 0;
    return std::exchange(incoming_, {});
  }
  Batch batch{.messages = {}, .disconnect_reason = {}, .more = true};
  while (batch.messages.size() < limit) {
    incoming_bytes_ -= incoming_.messages.front().size();
    batch.messages.push_back(std::move(incoming_.messages.front()));
    incoming_.messages.pop_front();
  }
  return batch;
}

void StdioTransport::stop() {
  if (!worker_.joinable()) return;
  worker_.request_stop();
  worker_.join();
}

bool StdioTransport::receive(std::string_view bytes, std::string& partial, int protocol_log) {
  bool wake = false;
  while (!bytes.empty()) {
    const auto newline = bytes.find('\n');
    partial.append(bytes.substr(0, newline));
    if (partial.size() > MAX_MESSAGE) {
      return false;
    }
    if (newline == std::string_view::npos) {
      break;
    }
    log_frame(protocol_log, log_prefix_, "<- ", partial);
    bytes.remove_prefix(newline + 1);

    std::lock_guard lock(mutex_);
    if (!partial.empty()) {
      wake = wake || incoming_.messages.empty();
      incoming_bytes_ += partial.size();
      incoming_.messages.push_back(std::exchange(partial, {}));
    }
  }
  if (wake) {
    wake_ui_();
  }
  return true;
}

bool StdioTransport::receive_queue_full() {
  std::lock_guard lock(mutex_);
  return incoming_.messages.size() >= MAX_FRAMES || incoming_bytes_ >= MAX_QUEUED;
}

void StdioTransport::stop_sending() {
  std::lock_guard lock(mutex_);
  accepting_writes_ = false;
  outgoing_.clear();
  outgoing_bytes_ = 0;
}

void StdioTransport::report_disconnect(std::string reason) {
  {
    std::lock_guard lock(mutex_);
    incoming_.disconnect_reason = std::move(reason);
  }
  wake_ui_();
}

void StdioTransport::run(std::stop_token stop, AgentCommand command, const std::string& protocol_log_path) {
  FileDescriptor protocol_log;
  if (!protocol_log_path.empty()) {
    const int fd = open(protocol_log_path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NONBLOCK, 0600);
    if (fd == -1) check_error(errno, "Open protocol log " + protocol_log_path);
    protocol_log.reset(fd);
    struct stat info{};
    check_syscall(fstat(fd, &info), "Inspect protocol log");
    if (!S_ISREG(info.st_mode)) {
      check_error(EINVAL, "Use a regular file for the protocol log " + protocol_log_path);
    }
  }

  Pipe input;
  Pipe output;
  Pipe errors;
  make_nonblocking(input.write_end);
  make_nonblocking(output.read_end);
  make_nonblocking(errors.read_end);
#if defined(__APPLE__)
  check_syscall(fcntl(input.write_end.get(), F_SETNOSIGPIPE, 1), "Disable SIGPIPE on agent input");
#endif

  SpawnOptions options;
  check_error(posix_spawn_file_actions_adddup2(&options.files, input.read_end.get(), STDIN_FILENO), "Redirect stdin");
  check_error(posix_spawn_file_actions_adddup2(&options.files, output.write_end.get(), STDOUT_FILENO),
              "Redirect stdout");
  check_error(posix_spawn_file_actions_adddup2(&options.files, errors.write_end.get(), STDERR_FILENO),
              "Redirect stderr");
  check_error(posix_spawnattr_setpgroup(&options.attributes, 0), "Set agent process group");
  options.set_flags(POSIX_SPAWN_SETPGROUP);
  const auto pid = options.spawn(command);
  AgentStderr agent_stderr{errors.read_end, {}};
  Child child{pid, agent_stderr};
  input.read_end.reset();
  output.write_end.reset();
  errors.write_end.reset();

#if defined(__linux__)
  // Keep SIGPIPE blocked until this worker exits so writes report EPIPE.
  // Block it after spawning so the agent inherits the original signal mask.
  sigset_t blocked;
  sigemptyset(&blocked);
  sigaddset(&blocked, SIGPIPE);
  check_error(pthread_sigmask(SIG_BLOCK, &blocked, nullptr), "Block SIGPIPE in agent I/O worker");
#endif

  std::string frame;
  std::size_t written = 0;
  std::string partial;
  std::string failure;
  std::array<char, 8192> buffer;
  auto shutdown_deadline = Clock::time_point::max();
  auto output_deadline = Clock::time_point::max();
  while (Clock::now() < output_deadline) {
    if (frame.empty()) {
      std::lock_guard lock(mutex_);
      if (!outgoing_.empty()) {
        frame = std::move(outgoing_.front());
        outgoing_.pop_front();
        outgoing_bytes_ -= frame.size();
        written = 0;
      }
    }

    if (stop.stop_requested()) {
      if (shutdown_deadline == Clock::time_point::max()) {
        shutdown_deadline = Clock::now() + 100ms;
      }
      if (input.write_end.get() >= 0 && (frame.empty() || Clock::now() >= shutdown_deadline)) {
        stop_sending();
        input.write_end.reset();
        frame.clear();
        output_deadline = Clock::now() + 100ms;
      }
    }

    // Apply backpressure between reads. One completed frame and the rest of this read can exceed the threshold.
    const bool read_paused = receive_queue_full();
    if (read_paused && input.write_end.get() == -1 && !stop.stop_requested()) {
      output_deadline = Clock::now() + FINAL_OUTPUT_IDLE_TIMEOUT;
    }
    std::array<pollfd, 3> fds{{
        {read_paused ? -1 : output.read_end.get(), POLLIN, 0},
        {errors.read_end.get(), POLLIN, 0},
        {frame.empty() ? -1 : input.write_end.get(), POLLOUT, 0},
    }};
    if (poll(fds.data(), fds.size(), 20) < 0) {
      if (errno == EINTR) {
        continue;
      }
      failure = "Poll agent pipes: " + std::string(std::strerror(errno));
      break;
    }

    if (fds[1].revents) {
      agent_stderr.read_chunk();
    }

    if (fds[0].revents) {
      const auto count = read(output.read_end.get(), buffer.data(), buffer.size());
      if (count > 0) {
        if (input.write_end.get() == -1 && !stop.stop_requested()) {
          output_deadline = Clock::now() + FINAL_OUTPUT_IDLE_TIMEOUT;
        }
        if (!receive({buffer.data(), static_cast<std::size_t>(count)}, partial, protocol_log.get())) {
          failure = "Agent message exceeded its size limit";
          break;
        }
      } else if (count == 0) {
        break;
      } else if (errno != EINTR && errno != EAGAIN) {
        failure = "Read agent output: " + std::string(std::strerror(errno));
        break;
      }
    } else if (!read_paused && exited(pid) && poll(fds.data(), 1, 0) == 0) {
      break;
    }

    if (fds[2].revents) {
      const auto count = write(input.write_end.get(), frame.data() + written, frame.size() - written);
      if (count > 0) {
        written += static_cast<std::size_t>(count);
        if (written == frame.size()) {
          log_frame(protocol_log.get(), log_prefix_, "-> ", std::string_view(frame).substr(0, frame.size() - 1));
          frame.clear();
        }
      } else if (count < 0 && errno != EINTR && errno != EAGAIN) {
        failure = "Write to agent: " + std::string(std::strerror(errno));
        stop_sending();
        input.write_end.reset();
        frame.clear();
        // Let the agent finish writing, with an idle timeout for agents that keep stdout open.
        output_deadline = Clock::now() + FINAL_OUTPUT_IDLE_TIMEOUT;
      }
    }
  }

  stop_sending();
  input.write_end.reset();
  output.read_end.reset();
  const auto status = child.finish();
  if (!stop.stop_requested()) {
    // A descendant can inherit stderr and outlive the process group.
    const auto deadline = Clock::now() + 50ms;
    while (errors.read_end.get() >= 0 && Clock::now() < deadline && agent_stderr.read_chunk()) {
    }
    if (failure.empty()) {
      failure = partial.empty() ? "Agent disconnected" : "Agent disconnected during a JSON-RPC message";
    }
    failure += " (" + process_status(status) + ")";
    if (!agent_stderr.tail.empty()) {
      failure += "\nAgent stderr:\n" + agent_stderr.tail;
    }
    report_disconnect(std::move(failure));
  }
}

}  // namespace mitten
