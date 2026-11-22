#pragma once

#include <condition_variable>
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
  void set_directory(std::string_view directory);
  std::string branch() const;

private:
  void refresh(std::stop_token stop);

  std::function<void()> on_change_;
  mutable std::mutex mutex_;
  std::condition_variable_any changed_;
  std::string directory_;
  std::string branch_;
  std::jthread worker_;
};

}  // namespace mitten
