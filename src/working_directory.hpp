#pragma once

#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

namespace mitten {

std::string abbreviate_home(std::string_view directory, std::string_view home);
std::string git_branch(const std::filesystem::path& directory);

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
