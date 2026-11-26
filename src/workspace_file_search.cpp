#include "workspace_file_search.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>

#include <algorithm>
#include <array>
#include <ranges>
#include <unordered_set>
#include <utility>

#include "process_spawn.hpp"
#include "prompt_attachment.hpp"

namespace mitten {
namespace {

namespace fs = std::filesystem;
constexpr std::size_t MAX_MATCHES = 100;

std::optional<std::string> git_files(const fs::path& cwd, std::stop_token stop) {
  int descriptors[2];
  if (pipe(descriptors) != 0) return std::nullopt;
  pid_t pid;
  try {
    process::check_syscall(fcntl(descriptors[0], F_SETFD, FD_CLOEXEC), "Mark Git output pipe close-on-exec");
    process::check_syscall(fcntl(descriptors[1], F_SETFD, FD_CLOEXEC), "Mark Git output pipe close-on-exec");
    process::SpawnOptions options;
    process::check_error(posix_spawn_file_actions_addchdir_np(&options.files, cwd.c_str()), "Set Git directory");
    process::check_error(posix_spawn_file_actions_addopen(&options.files, STDIN_FILENO, "/dev/null", O_RDONLY, 0),
                         "Redirect Git input");
    process::check_error(posix_spawn_file_actions_adddup2(&options.files, descriptors[1], STDOUT_FILENO),
                         "Read Git output");
    process::check_error(posix_spawn_file_actions_addopen(&options.files, STDERR_FILENO, "/dev/null", O_WRONLY, 0),
                         "Redirect Git diagnostics");
    options.set_flags(0);
    AgentCommand command{.argv = {"git", "ls-files", "--cached", "--others", "--exclude-standard", "-z", "--", "."}};
    pid = options.spawn(command);
  } catch (const std::system_error&) {
    close(descriptors[0]);
    close(descriptors[1]);
    return std::nullopt;
  }
  close(descriptors[1]);
  std::string output;
  bool complete = false;
  pollfd descriptor{descriptors[0], POLLIN, 0};
  std::array<char, 16384> buffer;
  while (!stop.stop_requested()) {
    const auto ready = poll(&descriptor, 1, 50);
    if (ready == 0 || (ready < 0 && errno == EINTR)) continue;
    if (ready < 0) break;
    const auto count = read(descriptor.fd, buffer.data(), buffer.size());
    if (count < 0 && errno == EINTR) continue;
    if (count <= 0) {
      complete = count == 0;
      break;
    }
    output.append(buffer.data(), static_cast<std::size_t>(count));
  }
  close(descriptor.fd);
  if (!complete) kill(pid, SIGKILL);
  int status;
  pid_t ended;
  do {
    ended = waitpid(pid, &status, 0);
  } while (ended < 0 && errno == EINTR);
  if (ended != pid || !complete || !WIFEXITED(status) || WEXITSTATUS(status) != 0) return std::nullopt;
  return output;
}

bool valid_path(std::string_view path) {
  return !path.empty() && !std::ranges::any_of(path, [](unsigned char c) { return c < 32 || c == 127; });
}

std::vector<std::string> workspace_paths(const fs::path& cwd, std::stop_token stop) {
  std::vector<std::string> paths;
  if (const auto files = git_files(cwd, stop)) {
    std::unordered_set<std::string> directories;
    for (const auto part : *files | std::views::split('\0')) {
      if (stop.stop_requested()) break;
      const std::string_view path(part);
      if (!valid_path(path)) continue;
      paths.emplace_back(path);
      for (auto slash = path.rfind('/'); slash != path.npos;
           slash = slash == 0 ? path.npos : path.rfind('/', slash - 1)) {
        if (!directories.emplace(path.substr(0, slash + 1)).second) break;
        paths.emplace_back(path.substr(0, slash + 1));
      }
    }
  } else {
    std::error_code error;
    auto entry = fs::recursive_directory_iterator(cwd, fs::directory_options::skip_permission_denied, error);
    for (; !error && !stop.stop_requested() && entry != fs::recursive_directory_iterator{}; entry.increment(error)) {
      const auto name = entry->path().lexically_relative(cwd).string();
      const auto filename = entry->path().filename().native();
      if (filename.starts_with('.')) {
        entry.disable_recursion_pending();
        continue;
      }
      if (!valid_path(name)) continue;
      std::error_code type_error;
      if (entry->is_directory(type_error))
        paths.push_back(name + '/');
      else if (entry->is_regular_file(type_error))
        paths.push_back(name);
    }
  }
  std::ranges::sort(paths);
  paths.erase(std::ranges::unique(paths).begin(), paths.end());
  return paths;
}

char fold_ascii(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; }

std::optional<std::size_t> match_cost(std::string_view path, std::string_view query) {
  const auto name = path.ends_with('/') ? path.substr(0, path.size() - 1) : path;
  if (query.empty()) return name.contains('/') || name.starts_with('.') ? std::nullopt : std::optional<std::size_t>{0};
  if (name.starts_with('.')) return std::nullopt;
  if (path.starts_with(query)) return 0;
  std::size_t offset = 0;
  std::size_t gaps = 1;
  for (const char letter : query) {
    const auto found =
        std::ranges::find_if(path.substr(offset), [letter](char ch) { return fold_ascii(ch) == fold_ascii(letter); });
    if (found == path.end()) return std::nullopt;
    const auto next = static_cast<std::size_t>(found - path.begin());
    gaps += next - offset;
    offset = next + 1;
  }
  return gaps;
}

std::vector<std::string> fuzzy_matches(const std::vector<std::string>& paths, std::string_view query) {
  std::vector<std::pair<std::size_t, std::string_view>> ranked;
  for (const auto& path : paths) {
    if (const auto cost = match_cost(path, query)) ranked.emplace_back(*cost, path);
  }
  const auto end = ranked.begin() + std::min(ranked.size(), MAX_MATCHES);
  std::partial_sort(ranked.begin(), end, ranked.end());
  std::vector<std::string> matches;
  for (auto match = ranked.begin(); match != end; ++match) matches.emplace_back(match->second);
  return matches;
}

}  // namespace

WorkspaceFileSearch::WorkspaceFileSearch(std::function<void()> wake)
    : wake_(std::move(wake)), worker_([this](std::stop_token stop) { run(stop); }) {}

void WorkspaceFileSearch::request(fs::path cwd, std::string query, bool new_palette) {
  {
    std::lock_guard lock(mutex_);
    if (new_palette) ++palette_;
    pending_ = Request{std::move(cwd), std::move(query), palette_, ++revision_};
    matches_.reset();
  }
  changed_.notify_one();
}

std::optional<std::vector<std::string>> WorkspaceFileSearch::take_matches() {
  std::lock_guard lock(mutex_);
  return std::exchange(matches_, std::nullopt);
}

void WorkspaceFileSearch::run(std::stop_token stop) {
  std::uint64_t indexed_palette = 0;
  fs::path indexed_cwd;
  std::vector<std::string> paths;
  std::unique_lock lock(mutex_);
  while (changed_.wait(lock, stop, [this] { return pending_.has_value(); }) && !stop.stop_requested()) {
    auto request = std::move(*std::exchange(pending_, std::nullopt));
    lock.unlock();
    std::vector<std::string> matches;
    if (request.query.contains('/') || request.query.starts_with('.')) {
      matches = complete_attachment_path(request.cwd, request.query);
    } else {
      if (indexed_palette != request.palette || indexed_cwd != request.cwd) {
        paths = workspace_paths(request.cwd, stop);
        indexed_palette = request.palette;
        indexed_cwd = request.cwd;
      }
      if (stop.stop_requested()) return;
      lock.lock();
      const bool superseded = request.revision != revision_;
      lock.unlock();
      if (!superseded) matches = fuzzy_matches(paths, request.query);
    }
    lock.lock();
    if (request.revision != revision_ || stop.stop_requested()) continue;
    matches_ = std::move(matches);
    lock.unlock();
    wake_();
    lock.lock();
  }
}

}  // namespace mitten
