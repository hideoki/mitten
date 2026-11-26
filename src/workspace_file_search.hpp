#pragma once

#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace mitten {

class WorkspaceFileSearch {
public:
  explicit WorkspaceFileSearch(std::function<void()> wake);
  void request(std::filesystem::path cwd, std::string query, bool new_palette);
  std::optional<std::vector<std::string>> take_matches();

private:
  struct Request {
    std::filesystem::path cwd;
    std::string query;
    std::uint64_t palette;
    std::uint64_t revision;
  };

  void run(std::stop_token stop);

  std::function<void()> wake_;
  std::mutex mutex_;
  std::condition_variable_any changed_;
  std::optional<Request> pending_;
  std::optional<std::vector<std::string>> matches_;
  std::uint64_t palette_ = 0;
  std::uint64_t revision_ = 0;
  std::jthread worker_;
};

}  // namespace mitten
