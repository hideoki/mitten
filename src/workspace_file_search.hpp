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
  struct Worktree {
    std::string path;
    std::string branch;
    bool detached = false;
  };
  struct Result {
    std::vector<Worktree> worktrees;
    std::vector<std::string> matches;
    bool limited = false;
  };

  explicit WorkspaceFileSearch(std::function<void()> wake);
  ~WorkspaceFileSearch();
  void request(std::filesystem::path cwd, std::vector<std::string> roots, std::string query, bool new_palette);
  void request_directories(std::filesystem::path cwd, std::string query);
  void cancel();
  std::optional<Result> take_matches();

private:
  struct Request {
    std::filesystem::path cwd;
    std::vector<std::string> roots;
    std::string query;
    std::stop_token scan;
    std::uint64_t revision;
    bool directories = false;
  };

  void run(std::stop_token stop);

  std::function<void()> wake_;
  std::mutex mutex_;
  std::condition_variable_any changed_;
  std::optional<Request> pending_;
  std::optional<Result> matches_;
  std::filesystem::path cwd_;
  std::vector<std::string> roots_;
  std::stop_source scan_;
  std::uint64_t revision_ = 0;
  std::jthread worker_;
};

}  // namespace mitten
