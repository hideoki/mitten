#include "workspace_file_search.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <ranges>
#include <span>
#include <string_view>
#include <unordered_map>
#include <utility>

#include "file_descriptor.hpp"
#include "process_spawn.hpp"
#include "working_directory.hpp"

namespace mitten {
namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr std::size_t MAX_MATCHES = 100;
constexpr std::size_t MAX_PATHS = 20'000;
constexpr std::size_t MAX_BYTES = 4 * 1024 * 1024;
constexpr auto SCAN_TIME = 2s;

struct GitListing {
  std::string output;
  bool limited = false;
};

std::optional<GitListing> git_listing(AgentCommand command, const fs::path& cwd, std::stop_token stop,
                                      Clock::time_point deadline, std::size_t& byte_budget) {
  int descriptors[2];
  if (pipe(descriptors) != 0) return std::nullopt;
  FileDescriptor input(descriptors[0]);
  FileDescriptor output(descriptors[1]);
  pid_t pid;
  try {
    process::check_syscall(fcntl(input.get(), F_SETFD, FD_CLOEXEC), "Mark Git output pipe close-on-exec");
    process::check_syscall(fcntl(output.get(), F_SETFD, FD_CLOEXEC), "Mark Git output pipe close-on-exec");
    process::SpawnOptions options;
    process::check_error(posix_spawn_file_actions_addchdir_np(&options.files, cwd.c_str()), "Set Git directory");
    process::check_error(posix_spawn_file_actions_addopen(&options.files, STDIN_FILENO, "/dev/null", O_RDONLY, 0),
                         "Redirect Git input");
    process::check_error(posix_spawn_file_actions_adddup2(&options.files, output.get(), STDOUT_FILENO),
                         "Read Git output");
    process::check_error(posix_spawn_file_actions_addopen(&options.files, STDERR_FILENO, "/dev/null", O_WRONLY, 0),
                         "Redirect Git diagnostics");
    process::check_error(posix_spawnattr_setpgroup(&options.attributes, 0), "Set Git process group");
    options.set_flags(POSIX_SPAWN_SETPGROUP);
    pid = options.spawn(command);
  } catch (const std::system_error&) {
    return std::nullopt;
  }
  output.reset();
  GitListing listing;
  bool complete = false;
  pollfd descriptor{input.get(), POLLIN, 0};
  std::array<char, 16384> buffer;
  while (!stop.stop_requested() && Clock::now() < deadline) {
    const auto ready = poll(&descriptor, 1, 50);
    if (ready == 0 || (ready < 0 && errno == EINTR)) continue;
    if (ready < 0) break;
    const auto count = read(input.get(), buffer.data(), buffer.size());
    if (count < 0 && errno == EINTR) continue;
    if (count <= 0) {
      complete = count == 0;
      break;
    }
    const auto used = std::min(static_cast<std::size_t>(count), byte_budget);
    listing.output.append(buffer.data(), used);
    byte_budget -= used;
    if (static_cast<std::size_t>(count) > used) {
      listing.limited = true;
      break;
    }
  }
  input.reset();
  int status;
  while (complete && !stop.stop_requested() && Clock::now() < deadline) {
    const auto ended = waitpid(pid, &status, WNOHANG);
    if (ended == pid) {
      if (WIFEXITED(status) && WEXITSTATUS(status) == 0) return listing;
      return std::nullopt;
    }
    if (ended < 0 && errno != EINTR) return std::nullopt;
    std::this_thread::sleep_for(10ms);
  }
  kill(-pid, SIGKILL);
  while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
  if (stop.stop_requested() || (!listing.limited && Clock::now() < deadline)) return std::nullopt;
  const auto last = listing.output.rfind('\0');
  listing.output.resize(last == std::string::npos ? 0 : last + 1);
  listing.limited = true;
  return listing;
}

bool valid_path(std::string_view path) {
  return !path.empty() && !std::ranges::any_of(path, [](unsigned char c) { return c < 32 || c == 127; });
}

WorkspaceFileSearch::Result directory_candidates(const fs::path& cwd, std::string_view query, std::stop_token stop) {
  WorkspaceFileSearch::Result result;
  if (query == "~") query = "~/";
  result.matches = complete_path(cwd, query, PathKind::Directories, stop);
  std::erase_if(result.matches, [](const auto& path) { return !valid_path(path) || path.starts_with(' '); });
  if (result.matches.size() > MAX_MATCHES) {
    result.matches.resize(MAX_MATCHES);
    result.limited = true;
  }
  if (stop.stop_requested() || (!query.empty() && !query.ends_with('/')) || query.contains('\0')) return result;
  auto budget = MAX_BYTES;
  const auto listing = git_listing({.argv = {"git", "worktree", "list", "--porcelain", "-z"}, .env = {}},
                                   cwd / expand_session_path(query), stop, Clock::now() + SCAN_TIME, budget);
  if (!listing || listing->limited) return result;

  constexpr std::string_view WORKTREE = "worktree ";
  constexpr std::string_view BRANCH = "branch refs/heads/";
  WorkspaceFileSearch::Worktree entry;
  std::string_view fields(listing->output);
  while (!fields.empty() && !stop.stop_requested()) {
    const auto end = fields.find('\0');
    if (end == fields.npos) break;
    const auto field = fields.substr(0, end);
    fields.remove_prefix(end + 1);
    if (field.empty()) {
      if (valid_path(entry.path) && fs::path(entry.path).is_absolute()) result.worktrees.push_back(std::move(entry));
      entry = {};
    } else if (field.starts_with(WORKTREE)) {
      entry = {.path = std::string(field.substr(WORKTREE.size())), .branch = {}};
    } else if (field.starts_with(BRANCH)) {
      entry.branch = field.substr(BRANCH.size());
    } else if (field == "detached") {
      entry.detached = true;
    } else if (field == "bare" || field.starts_with("prunable")) {
      entry.path.clear();
    }
  }
  return result;
}

struct WorkspaceIndex {
  struct PathOffsets { std::size_t match; std::size_t display; };
  std::unordered_map<std::string, PathOffsets> paths;
  std::size_t bytes = 0;
  std::size_t visited = 0;
  std::size_t git_bytes_left = MAX_BYTES;
  bool limited = false;

  bool within_budget(Clock::time_point deadline) {
    if (visited++ >= MAX_PATHS || Clock::now() >= deadline) limited = true;
    return !limited;
  }

  void add(std::string_view prefix, bool primary, std::string_view relative) {
    if (!valid_path(relative)) return;
    const auto size = prefix.size() + relative.size();
    if (paths.size() == MAX_PATHS || size > MAX_BYTES - bytes) {
      limited = true;
      return;
    }
    std::string path(prefix);
    path.append(relative);
    if (paths.emplace(std::move(path), PathOffsets{prefix.size(), primary ? prefix.size() : 0}).second) bytes += size;
  }
};

void scan_root(WorkspaceIndex& index, const fs::path& cwd, bool primary, std::stop_token stop,
               Clock::time_point deadline) {
  if (stop.stop_requested() || !index.within_budget(deadline)) return;
  auto prefix = cwd.string();
  if (!valid_path(prefix)) return;
  if (!prefix.ends_with('/')) prefix += '/';
  if (const auto listing = git_listing(
          {.argv = {"git", "ls-files", "--cached", "--others", "--exclude-standard", "-z", "--", "."}, .env = {}}, cwd,
          stop, deadline, index.git_bytes_left)) {
    for (const auto part : listing->output | std::views::split('\0')) {
      if (stop.stop_requested() || !index.within_budget(deadline)) break;
      const std::string_view path(part);
      if (!valid_path(path)) continue;
      index.add(prefix, primary, path);
      for (auto slash = path.rfind('/'); slash != path.npos;
           slash = slash == 0 ? path.npos : path.rfind('/', slash - 1)) {
        if (index.limited) break;
        index.add(prefix, primary, path.substr(0, slash + 1));
      }
    }
    index.limited = index.limited || listing->limited;
  } else if (!stop.stop_requested()) {
    std::error_code error;
    auto entry = fs::recursive_directory_iterator(cwd, fs::directory_options::skip_permission_denied, error);
    for (; !error && !stop.stop_requested() && entry != fs::recursive_directory_iterator{}; entry.increment(error)) {
      if (!index.within_budget(deadline)) break;
      const auto filename = entry->path().filename().native();
      if (filename.starts_with('.')) {
        entry.disable_recursion_pending();
        continue;
      }
      const auto name = entry->path().lexically_relative(cwd).string();
      if (!valid_path(name)) continue;
      std::error_code type_error;
      if (entry->is_directory(type_error))
        index.add(prefix, primary, name + '/');
      else if (entry->is_regular_file(type_error))
        index.add(prefix, primary, name);
    }
  }
}

WorkspaceIndex workspace_paths(const fs::path& cwd, std::span<const std::string> roots, std::stop_token stop) {
  WorkspaceIndex index;
  const auto deadline = Clock::now() + SCAN_TIME;
  scan_root(index, cwd, true, stop, deadline);
  for (const auto& root : roots) {
    if (index.limited || stop.stop_requested()) break;
    scan_root(index, root, false, stop, deadline);
  }
  return index;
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

std::vector<std::string> fuzzy_matches(const WorkspaceIndex& index, std::string_view query, std::stop_token stop) {
  std::vector<std::pair<std::size_t, std::string_view>> ranked;
  for (const auto& [path, offsets] : index.paths) {
    if (stop.stop_requested()) return {};
    const std::string_view absolute(path);
    if (const auto cost = match_cost(absolute.substr(offsets.match), query))
      ranked.emplace_back(*cost, absolute.substr(offsets.display));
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

WorkspaceFileSearch::~WorkspaceFileSearch() {
  worker_.request_stop();
  cancel();
}

void WorkspaceFileSearch::request(fs::path cwd, std::vector<std::string> roots, std::string query, bool new_palette) {
  {
    std::lock_guard lock(mutex_);
    if (new_palette || cwd != cwd_ || roots != roots_ || scan_.stop_requested()) {
      scan_.request_stop();
      scan_ = std::stop_source{};
      cwd_ = cwd;
      roots_ = roots;
    }
    pending_ = Request{std::move(cwd), std::move(roots), std::move(query), scan_.get_token(), ++revision_};
    matches_.reset();
  }
  changed_.notify_one();
}

void WorkspaceFileSearch::request_directories(fs::path cwd, std::string query) {
  {
    std::lock_guard lock(mutex_);
    scan_.request_stop();
    scan_ = std::stop_source{};
    pending_ = Request{std::move(cwd), {}, std::move(query), scan_.get_token(), ++revision_, true};
    matches_.reset();
  }
  changed_.notify_one();
}

void WorkspaceFileSearch::cancel() {
  std::lock_guard lock(mutex_);
  scan_.request_stop();
  ++revision_;
  pending_.reset();
  matches_.reset();
}

std::optional<WorkspaceFileSearch::Result> WorkspaceFileSearch::take_matches() {
  std::lock_guard lock(mutex_);
  return std::exchange(matches_, std::nullopt);
}

void WorkspaceFileSearch::run(std::stop_token stop) {
  std::stop_token indexed_scan;
  WorkspaceIndex index;
  std::unique_lock lock(mutex_);
  while (changed_.wait(lock, stop, [this] { return pending_.has_value(); }) && !stop.stop_requested()) {
    auto request = std::move(*std::exchange(pending_, std::nullopt));
    lock.unlock();
    Result result;
    if (request.directories) {
      result = directory_candidates(request.cwd, request.query, request.scan);
    } else if (request.query.contains('/') || request.query.starts_with('.')) {
      result.matches = complete_path(request.cwd, request.query, PathKind::FilesAndDirectories, request.scan);
    } else {
      if (indexed_scan != request.scan) {
        index = workspace_paths(request.cwd, request.roots, request.scan);
        indexed_scan = request.scan;
      }
      lock.lock();
      const bool superseded = request.revision != revision_;
      lock.unlock();
      if (!superseded) {
        result.matches = fuzzy_matches(index, request.query, request.scan);
        result.limited = index.limited;
      }
    }
    lock.lock();
    if (request.revision != revision_ || stop.stop_requested()) continue;
    matches_ = std::move(result);
    lock.unlock();
    wake_();
    lock.lock();
  }
}

}  // namespace mitten
