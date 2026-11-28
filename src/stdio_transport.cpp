#include "stdio_transport.hpp"

#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <sys/acl.h>
#endif

#include <array>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <format>
#include <glaze/glaze.hpp>
#include <system_error>
#include <utility>

#include "file_descriptor.hpp"
#include "process_spawn.hpp"

namespace mitten {
namespace {

using namespace process;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
constexpr std::size_t MAX_QUEUED = 2 * StdioTransport::MAX_FRAME_BYTES;
constexpr std::size_t MAX_FRAMES = 8192;
constexpr std::size_t MAX_STDERR = 4096;
constexpr auto FINAL_OUTPUT_IDLE_TIMEOUT = 1s;

#if defined(__APPLE__)
void check_protocol_log_acl(int fd, const std::string& path) {
  const auto acl = acl_get_fd_np(fd, ACL_TYPE_EXTENDED);
  if (acl == nullptr) {
    const int error = errno;
    if (error != ENOENT && error != ENOTSUP) check_error(error, "Inspect protocol log ACL " + path);
    return;
  }
  acl_entry_t entry;
  const bool has_entries = acl_get_entry(acl, ACL_FIRST_ENTRY, &entry) == 0;
  acl_free(acl);
  if (has_entries) {
    check_error(EACCES, "Unsafe protocol log " + path + ". Use a file without an extended ACL (chmod -N)");
  }
}
#endif

void append_malformed_frame(std::string& record, std::string_view frame) {
  constexpr std::string_view HEX = "0123456789abcdef";
  const bool escape_non_ascii = !glz::validate_utf8(frame.data(), frame.size());
  record.push_back('"');
  for (const unsigned char byte : frame) {
    if (byte < 0x20 || (escape_non_ascii && byte >= 0x80)) {
      record.append("\\u00").push_back(HEX[byte >> 4]);
      record.push_back(HEX[byte & 0xf]);
    } else {
      if (byte == '"' || byte == '\\') record.push_back('\\');
      record.push_back(static_cast<char>(byte));
    }
  }
  record.push_back('"');
}

void log_frame(int fd, std::uint64_t generation, std::string_view direction, std::string_view frame) {
  if (fd == -1) return;

  const auto timestamp = std::chrono::floor<std::chrono::microseconds>(std::chrono::system_clock::now());
  auto record = std::format(R"({{"timestamp":"{:%FT%T}Z","generation":{},"direction":"{}","message":)", timestamp,
                            generation, direction);
  record.reserve(record.size() + frame.size() + 2);
  constexpr glz::opts_validate VALIDATE_FRAME{{.null_terminated = false}};
  glz::skip value;
  if (!glz::read<VALIDATE_FRAME>(value, frame)) {
    auto json = std::string(frame);
    record += glz::minify_json(json);
  } else {
    append_malformed_frame(record, frame);
  }
  record += "}\n";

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

void make_nonblocking(const FileDescriptor& fd) {
  check_syscall(fcntl(fd.get(), F_SETFL, O_NONBLOCK), "Set nonblocking mode");
}

bool exited(pid_t pid) {
  siginfo_t info{};
  const int result = waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOHANG | WNOWAIT);
  return result == 0 && info.si_pid != 0;
}

std::optional<StdioTransport::JobControl> job_control_change(pid_t pid) {
  siginfo_t info{};
  // Consume stop/continue notifications while leaving exit status available for reaping.
  if (waitid(P_PID, static_cast<id_t>(pid), &info, WSTOPPED | WCONTINUED | WNOHANG) != 0 || info.si_pid == 0) {
    return {};
  }
  if (info.si_code == CLD_STOPPED) return StdioTransport::JobControl{info.si_status};
  if (info.si_code == CLD_CONTINUED) return StdioTransport::JobControl{};
  return {};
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
    if (kill(-pid, SIGTERM) == 0) {
      // Continue stopped group members only after requesting termination, so they can handle SIGTERM.
      kill(-pid, SIGCONT);
    }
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

}  // namespace

StdioTransport::StdioTransport(AgentCommand command, std::function<void()> wake_ui, std::string protocol_log_path,
                               std::uint64_t generation)
    : wake_ui_(std::move(wake_ui)),
      generation_(generation),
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
  if (!accepting_writes_ || message.size() > MAX_FRAME_BYTES || outgoing_.size() >= MAX_FRAMES ||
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

std::optional<StdioTransport::QueueStats> StdioTransport::try_queue_stats() {
  const std::unique_lock lock(mutex_, std::try_to_lock);
  if (!lock) return {};
  return QueueStats{outgoing_.size(), outgoing_bytes_, incoming_.messages.size(), incoming_bytes_, child_pid_};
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
    if (partial.size() > MAX_FRAME_BYTES) {
      return false;
    }
    if (newline == std::string_view::npos) {
      break;
    }
    log_frame(protocol_log, generation_, "recv", partial);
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
    child_pid_ = 0;
    incoming_.disconnect_reason = std::move(reason);
  }
  wake_ui_();
}

void StdioTransport::report_job_control(JobControl event) {
  {
    std::lock_guard lock(mutex_);
    incoming_.job_control = event;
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
    if (info.st_uid != geteuid() || (info.st_mode & (S_IRWXG | S_IRWXO)) != 0) {
      check_error(EACCES, "Unsafe protocol log " + protocol_log_path +
                              ". Use a file you own with owner-only permissions (chmod 600)");
    }
#if defined(__APPLE__)
    check_protocol_log_acl(fd, protocol_log_path);
#endif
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
  sigset_t signals;
  sigemptyset(&signals);
  check_error(posix_spawnattr_setsigmask(&options.attributes, &signals), "Clear agent signal mask");
  for (int signal : {SIGTERM, SIGPIPE, SIGTSTP, SIGTTIN, SIGTTOU, SIGCONT}) sigaddset(&signals, signal);
  check_error(posix_spawnattr_setsigdefault(&options.attributes, &signals), "Reset agent signal dispositions");
  // A session leader has its own process group and starts without a controlling terminal.
  options.set_flags(POSIX_SPAWN_SETSID | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK);
  const auto pid = options.spawn(command);
  AgentStderr agent_stderr{errors.read_end, {}};
  Child child{pid, agent_stderr};
  {
    std::lock_guard lock(mutex_);
    child_pid_ = pid;
  }
  input.read_end.reset();
  output.write_end.reset();
  errors.write_end.reset();

#if defined(__linux__)
  // Keep SIGPIPE blocked until this worker exits so writes report EPIPE.
  sigset_t blocked;
  sigemptyset(&blocked);
  sigaddset(&blocked, SIGPIPE);
  check_error(pthread_sigmask(SIG_BLOCK, &blocked, nullptr), "Block SIGPIPE in agent I/O worker");
#endif

  std::string frame;
  std::size_t written = 0;
  std::string partial;
  std::string failure;
  int stopped_signal = 0;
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

    if (const auto change = job_control_change(pid)) {
      stopped_signal = change->stop_signal;
      if (!stop.stop_requested()) report_job_control(*change);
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
          log_frame(protocol_log.get(), generation_, "send", std::string_view(frame).substr(0, frame.size() - 1));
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
  {
    std::lock_guard lock(mutex_);
    child_pid_ = 0;
  }
  if (!stop.stop_requested()) {
    // A descendant can inherit stderr and outlive the process group.
    const auto deadline = Clock::now() + 50ms;
    while (errors.read_end.get() >= 0 && Clock::now() < deadline && agent_stderr.read_chunk()) {
    }
    if (failure.empty()) {
      failure = partial.empty() ? "Agent disconnected" : "Agent disconnected during a JSON-RPC message";
    }
    if (stopped_signal != 0) failure += " while stopped by signal " + std::to_string(stopped_signal);
    failure += " (" + process_status(status) + ")";
    if (!agent_stderr.tail.empty()) {
      failure += "\nAgent stderr:\n" + agent_stderr.tail;
    }
    report_disconnect(std::move(failure));
  }
}

}  // namespace mitten
