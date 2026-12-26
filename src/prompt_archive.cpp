#include "prompt_archive.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#if defined(__APPLE__)
#include <sys/acl.h>
#endif

#include <array>
#include <chrono>
#include <cstdlib>
#include <glaze/json.hpp>
#include <utility>

#include "file_descriptor.hpp"
#include "process_spawn.hpp"

namespace mitten {
namespace {

namespace fs = std::filesystem;

constexpr auto HISTORY = "prompt-history.json";
constexpr auto LOCK = "prompt-history.lock";
constexpr auto TEMP = ".prompt-history.tmp";
constexpr std::size_t MAX_ENTRIES = 500;
constexpr std::size_t MAX_PROMPT = 32 * 1024;
constexpr std::size_t MAX_TEXT = 256 * 1024;
constexpr std::size_t MAX_FILE = 6 * MAX_TEXT + 3 * MAX_ENTRIES + 2;
constexpr std::size_t MAX_PENDING = 128;
constexpr auto LOCK_TIMEOUT = std::chrono::seconds(2);

using process::check_error;
using process::check_syscall;

void check_private(int fd, bool directory) {
  struct stat info{};
  check_syscall(fstat(fd, &info), "Inspect history permissions");
  if (info.st_uid != geteuid() || (info.st_mode & 0077) != 0 ||
      (directory ? !S_ISDIR(info.st_mode) : !S_ISREG(info.st_mode) || info.st_nlink != 1)) {
    check_error(EACCES, "History requires an owner-only directory and regular files");
  }
#if defined(__APPLE__)
  const auto acl = acl_get_fd_np(fd, ACL_TYPE_EXTENDED);
  if (acl) {
    acl_entry_t entry;
    const bool has_entries = acl_get_entry(acl, ACL_FIRST_ENTRY, &entry) == 0;
    acl_free(acl);
    if (has_entries) check_error(EACCES, "History requires files and directories without extended ACLs");
  } else if (errno != ENOENT && errno != ENOTSUP) {
    check_error(errno, "Inspect history ACL");
  }
#endif
}

void remove_if_present(int directory, const char* name) {
  if (unlinkat(directory, name, 0) != 0 && errno != ENOENT) check_error(errno, "Remove history file");
}

void lock_archive(int fd, std::stop_token stop) {
  const auto deadline = std::chrono::steady_clock::now() + LOCK_TIMEOUT;
  while (flock(fd, LOCK_EX | LOCK_NB) != 0) {
    if (errno != EWOULDBLOCK && errno != EAGAIN && errno != EINTR) check_error(errno, "Lock history file");
    if (stop.stop_requested() || std::chrono::steady_clock::now() >= deadline) {
      check_error(ETIMEDOUT, "Wait for the history lock");
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
}

std::vector<std::string> read_entries(int directory) {
  const FileDescriptor file(openat(directory, HISTORY, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
  if (file.get() == -1 && errno == ENOENT) return {};
  check_syscall(file.get(), "Open history file");
  check_private(file.get(), false);
  std::array<char, 8192> chunk;
  std::string contents;
  while (true) {
    const auto read_size = read(file.get(), chunk.data(), chunk.size());
    if (read_size < 0 && errno == EINTR) continue;
    if (read_size < 0) check_error(errno, "Read history file");
    if (read_size == 0) break;
    if (contents.size() + read_size > MAX_FILE) check_error(EFBIG, "History file exceeds its limit");
    contents.append(chunk.data(), static_cast<std::size_t>(read_size));
  }
  auto entries = glz::read_json<std::vector<std::string>>(contents);
  if (!entries) check_error(EINVAL, "Invalid history file. Use M-x clear-prompt-history to reset it");
  return std::move(*entries);
}

void retain_recent(std::vector<std::string>& entries) {
  std::size_t size = 0;
  std::size_t first = entries.size();
  while (first > 0 && entries.size() - first < MAX_ENTRIES && entries[first - 1].size() <= MAX_TEXT - size) {
    size += entries[--first].size();
  }
  entries.erase(entries.begin(), entries.begin() + first);
}

void write_entries(int directory, const std::vector<std::string>& entries) {
  auto json = glz::write_json(entries);
  if (!json) check_error(EINVAL, "Encode history file");
  remove_if_present(directory, TEMP);
  const FileDescriptor file(openat(directory, TEMP, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
  check_syscall(file.get(), "Create temporary history file");
  try {
    check_private(file.get(), false);
    std::string_view remaining(*json);
    while (!remaining.empty()) {
      const auto written = write(file.get(), remaining.data(), remaining.size());
      if (written < 0 && errno == EINTR) continue;
      if (written <= 0) check_error(written == 0 ? EIO : errno, "Write history file");
      remaining.remove_prefix(static_cast<std::size_t>(written));
    }
    check_syscall(fsync(file.get()), "Flush history file");
    check_syscall(renameat(directory, TEMP, directory, HISTORY), "Replace history file");
  } catch (...) {
    unlinkat(directory, TEMP, 0);
    throw;
  }
}

}  // namespace

std::expected<fs::path, std::string> prompt_state_directory() {
  if (const auto* state = std::getenv("XDG_STATE_HOME"); state && fs::path(state).is_absolute()) {
    return fs::path(state) / "mitten";
  }
  if (const auto* home = std::getenv("HOME"); home && fs::path(home).is_absolute()) {
    return fs::path(home) / ".local/state/mitten";
  }
  return std::unexpected("Set HOME or XDG_STATE_HOME to an absolute path for prompt history.");
}

PromptArchive::PromptArchive(fs::path directory) : directory_(std::move(directory)) {}

std::expected<std::vector<std::string>, std::string> PromptArchive::load(std::stop_token stop) const {
  return access(Action::Read, {}, stop);
}

std::expected<void, std::string> PromptArchive::record(std::string_view prompt, std::stop_token stop) const {
  if (prompt.empty() || prompt.size() > MAX_PROMPT) return {};
  return access(Action::Append, prompt, stop).transform([](const auto&) {});
}

std::expected<void, std::string> PromptArchive::clear(std::stop_token stop) const {
  return access(Action::Clear, {}, stop).transform([](const auto&) {});
}

std::expected<std::vector<std::string>, std::string> PromptArchive::access(Action action,
                                                                         std::string_view prompt,
                                                                         std::stop_token stop) const {
  try {
    if (action == Action::Append) {
      fs::create_directories(directory_.parent_path());
      if (mkdir(directory_.c_str(), 0700) != 0 && errno != EEXIST) check_error(errno, "Create history directory");
    }
    const FileDescriptor directory(open(directory_.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (directory.get() == -1 && errno == ENOENT && action != Action::Append) return std::vector<std::string>{};
    check_syscall(directory.get(), "Open history directory");
    check_private(directory.get(), true);
    const FileDescriptor lock(
        openat(directory.get(), LOCK, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600));
    check_syscall(lock.get(), "Open history lock");
    check_private(lock.get(), false);
    lock_archive(lock.get(), stop);

    if (action == Action::Clear) {
      remove_if_present(directory.get(), TEMP);
      remove_if_present(directory.get(), HISTORY);
      return std::vector<std::string>{};
    }
    auto entries = read_entries(directory.get());
    if (action == Action::Append) entries.emplace_back(prompt);
    retain_recent(entries);
    if (action == Action::Append) write_entries(directory.get(), entries);
    return entries;
  } catch (const std::system_error& error) {
    return std::unexpected("Prompt history: " + std::string(error.what()));
  }
}

PromptArchiveWorker::PromptArchiveWorker(fs::path directory, std::function<void()> wake)
    : archive_(std::move(directory)), wake_(std::move(wake)), worker_([this](std::stop_token stop) { run(stop); }) {}

PromptArchiveWorker::~PromptArchiveWorker() {
  std::unique_lock lock(mutex_);
  closing_ = true;
  changed_.notify_all();
  // Give queued writes a chance to reach disk on ordinary exit, even if the lock is briefly held.
  if (!changed_.wait_for(lock, LOCK_TIMEOUT, [this] { return jobs_.empty() && !busy_; })) worker_.request_stop();
}

std::expected<std::uint64_t, std::string> PromptArchiveWorker::load() { return enqueue(Action::Load); }

std::expected<void, std::string> PromptArchiveWorker::record(std::string_view prompt) {
  if (prompt.empty() || prompt.size() > MAX_PROMPT) return {};
  return enqueue(Action::Record, prompt).transform([](auto) {});
}

std::expected<std::uint64_t, std::string> PromptArchiveWorker::clear() { return enqueue(Action::Clear); }

std::expected<std::uint64_t, std::string> PromptArchiveWorker::enqueue(Action action, std::string_view prompt) {
  std::lock_guard lock(mutex_);
  if (jobs_.size() + replies_.size() >= MAX_PENDING) return std::unexpected("Prompt history queue is full");
  jobs_.push_back({action, ++sequence_, std::string(prompt)});
  changed_.notify_one();
  return sequence_;
}

std::vector<PromptArchiveWorker::Reply> PromptArchiveWorker::take_replies() {
  std::lock_guard lock(mutex_);
  return std::exchange(replies_, {});
}

void PromptArchiveWorker::run(std::stop_token stop) {
  std::unique_lock lock(mutex_);
  while (changed_.wait(lock, stop, [this] { return closing_ || !jobs_.empty(); }) && !stop.stop_requested() &&
         !jobs_.empty()) {
    auto job = std::move(jobs_.front());
    jobs_.pop_front();
    if (closing_ && job.action == Action::Load) continue;
    busy_ = true;
    lock.unlock();
    Reply reply{job.action, job.id, {}};
    if (job.action == Action::Load) {
      reply.entries = archive_.load(stop);
    } else {
      const auto result = job.action == Action::Clear ? archive_.clear(stop) : archive_.record(job.prompt, stop);
      if (!result) reply.entries = std::unexpected(result.error());
    }
    lock.lock();
    busy_ = false;
    if (closing_) {
      changed_.notify_all();
    } else if (job.action != Action::Record || !reply.entries) {
      replies_.push_back(std::move(reply));
      lock.unlock();
      wake_();
      lock.lock();
    }
  }
  changed_.notify_all();
}

}  // namespace mitten
