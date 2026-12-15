#include "working_directory.hpp"

#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <utility>

namespace mitten {
namespace {

namespace fs = std::filesystem;

std::string first_line(const fs::path& path) {
  std::error_code error;
  if (!fs::is_regular_file(path, error)) return {};
  std::ifstream file(path);
  std::array<char, 4096> buffer;
  if (!file.getline(buffer.data(), buffer.size())) return {};
  auto line = std::string(buffer.data());
  if (line.ends_with('\r')) line.pop_back();
  return line;
}

std::string branch_from_head(const fs::path& head) {
  constexpr std::string_view branch_prefix = "refs/heads/";
  std::error_code error;
  if (const auto target = fs::read_symlink(head, error).string(); !error) {
    return target.starts_with(branch_prefix) ? target.substr(branch_prefix.size()) : std::string{};
  }
  constexpr std::string_view head_prefix = "ref: refs/heads/";
  const auto ref = first_line(head);
  return ref.starts_with(head_prefix) ? ref.substr(head_prefix.size()) : std::string{};
}

}  // namespace

std::expected<std::string, std::string> resolve_directory(std::string_view base, std::string_view path) {
  if (path.contains('\0')) return std::unexpected("The directory contains an invalid character.");
  const auto requested = fs::path(base) / fs::path(path);
  std::error_code error;
  const auto directory = fs::canonical(requested, error);
  if (error || !fs::is_directory(directory, error) || access(directory.c_str(), R_OK | X_OK) != 0) {
    return std::unexpected("Could not access directory " + requested.string());
  }
  return directory.string();
}

std::expected<std::vector<std::string>, std::string> resolve_workspace_roots(
    std::string_view primary, std::span<const std::string> paths) {
  auto cwd = resolve_directory(primary, {});
  if (!cwd) return std::unexpected(cwd.error());
  std::vector<std::string> roots;
  for (const auto& path : paths) {
    if (path.empty()) return std::unexpected("An additional directory path is empty.");
    auto directory = resolve_directory(*cwd, path);
    if (!directory) return std::unexpected(directory.error());
    if (*directory != *cwd && !std::ranges::contains(roots, *directory)) roots.push_back(std::move(*directory));
  }
  return roots;
}

std::string expand_session_path(std::string_view path) {
  if (path == "~" || path.starts_with("~/")) {
    if (const auto* home = std::getenv("HOME"); home && fs::path(home).is_absolute())
      return home + std::string(path.substr(1));
  }
  return std::string(path);
}

std::vector<std::string> complete_path(const fs::path& cwd, std::string_view query, PathKind kind,
                                       std::stop_token stop) {
  if (query.contains('\0')) return {};

  const auto slash = query.rfind('/');
  const auto name_start = slash == std::string_view::npos ? 0 : slash + 1;
  const auto directory = query.substr(0, name_start);
  const auto prefix = query.substr(name_start);
  std::vector<std::string> matches;
  std::error_code error;
  const auto parent = kind == PathKind::Directories ? expand_session_path(directory) : std::string(directory);
  auto entry = fs::directory_iterator(cwd / parent, error);
  for (; !error && !stop.stop_requested() && entry != fs::directory_iterator{}; entry.increment(error)) {
    const auto name = entry->path().filename().string();
    if (!name.starts_with(prefix) || (name.starts_with('.') && !prefix.starts_with('.'))) continue;

    std::error_code status_error;
    const auto status = entry->status(status_error);
    if (status_error) continue;
    if (fs::is_directory(status)) {
      const bool literal_tilde = kind == PathKind::Directories && directory.empty() && name == "~";
      matches.push_back(literal_tilde ? "./~/" : std::string(directory) + name + '/');
    } else if (kind == PathKind::FilesAndDirectories && fs::is_regular_file(status)) {
      matches.push_back(std::string(directory) + name);
    }
  }
  std::ranges::sort(matches);
  return matches;
}

std::string abbreviate_home(std::string_view directory, std::string_view home) {
  while (home.size() > 1 && home.ends_with('/')) home.remove_suffix(1);
  if (!home.starts_with('/') || !directory.starts_with(home)) return std::string(directory);
  const auto suffix = directory.substr(home.size());
  if (suffix.empty()) return "~";
  if (home == "/") return "~/" + std::string(suffix);
  return suffix.starts_with('/') ? "~" + std::string(suffix) : std::string(directory);
}

std::string git_branch(const fs::path& directory) {
  std::error_code error;
  if (!directory.is_absolute() || !fs::is_directory(directory, error)) return {};
  for (auto parent = fs::canonical(directory, error); !error;) {
    const auto marker = parent / ".git";
    const auto type = fs::status(marker, error);
    if (fs::is_directory(type)) return branch_from_head(marker / "HEAD");
    if (fs::is_regular_file(type)) {
      constexpr std::string_view prefix = "gitdir: ";
      const auto pointer = first_line(marker);
      if (!pointer.starts_with(prefix) || pointer.size() == prefix.size()) return {};
      return branch_from_head(parent / pointer.substr(prefix.size()) / "HEAD");
    }
    if (fs::exists(type) || (error && error != std::errc::no_such_file_or_directory) || parent == parent.root_path()) {
      break;
    }
    parent = parent.parent_path();
    error.clear();
  }
  return {};
}

GitBranchStatus::GitBranchStatus(std::function<void()> on_change)
    : on_change_(std::move(on_change)), worker_([this](std::stop_token stop) { refresh(stop); }) {}

void GitBranchStatus::set_directory(std::string_view directory, std::uint64_t owner) {
  {
    std::lock_guard lock(mutex_);
    if (directory_ == directory && owner_ == owner) return;
    owner_ = owner;
    ++revision_;
    directory_ = directory;
    branch_.clear();
  }
  changed_.notify_one();
}

std::string GitBranchStatus::branch() const {
  std::lock_guard lock(mutex_);
  return branch_;
}

void GitBranchStatus::refresh(std::stop_token stop) {
  using namespace std::chrono_literals;
  std::unique_lock lock(mutex_);
  while (changed_.wait(lock, stop, [this] { return !directory_.empty(); }) && !stop.stop_requested()) {
    const auto revision = revision_;
    const auto directory = directory_;
    lock.unlock();
    auto branch = git_branch(directory);
    lock.lock();
    if (stop.stop_requested()) return;
    if (revision_ != revision) continue;
    if (branch_ != branch) {
      branch_ = std::move(branch);
      lock.unlock();
      on_change_();
      lock.lock();
    }
    changed_.wait_for(lock, stop, 1s, [&] { return revision_ != revision; });
  }
}

}  // namespace mitten
