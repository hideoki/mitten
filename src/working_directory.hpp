#pragma once

#include <condition_variable>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace mitten {

enum class PathKind { FilesAndDirectories, Directories };
std::vector<std::string> complete_path(const std::filesystem::path& cwd, std::string_view query, PathKind kind,
                                       std::stop_token stop = {});
std::string expand_session_path(std::string_view path);
std::string abbreviate_home(std::string_view directory, std::string_view home);
std::string git_branch(const std::filesystem::path& directory);
std::expected<std::string, std::string> resolve_directory(std::string_view base, std::string_view path);
std::expected<std::vector<std::string>, std::string> resolve_workspace_roots(
    std::string_view primary, std::span<const std::string> paths);

class GitBranchStatus {
public:
  explicit GitBranchStatus(std::function<void()> on_change);
  void set_directory(std::string_view directory, std::uint64_t owner = 0);
  std::string branch() const;

private:
  void refresh(std::stop_token stop);

  std::function<void()> on_change_;
  mutable std::mutex mutex_;
  std::condition_variable_any changed_;
  std::string directory_;
  std::uint64_t owner_ = 0;
  std::uint64_t revision_ = 0;
  std::string branch_;
  std::jthread worker_;
};

}  // namespace mitten
