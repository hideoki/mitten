#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <expected>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace mitten {

std::expected<std::filesystem::path, std::string> prompt_state_directory();

class PromptArchive {
public:
  explicit PromptArchive(std::filesystem::path directory);

  std::expected<std::vector<std::string>, std::string> load(std::stop_token stop = {}) const;
  std::expected<void, std::string> record(std::string_view prompt, std::stop_token stop = {}) const;
  std::expected<void, std::string> clear(std::stop_token stop = {}) const;

private:
  enum class Action { Read, Append, Clear };
  std::expected<std::vector<std::string>, std::string> access(Action action, std::string_view prompt,
                                                            std::stop_token stop) const;
  std::filesystem::path directory_;
};

class PromptArchiveWorker {
public:
  enum class Action { Load, Record, Clear };
  struct Reply {
    Action action;
    std::uint64_t id;
    std::expected<std::vector<std::string>, std::string> entries;
  };

  PromptArchiveWorker(std::filesystem::path directory, std::function<void()> wake);
  ~PromptArchiveWorker();
  std::expected<std::uint64_t, std::string> load();
  std::expected<void, std::string> record(std::string_view prompt);
  std::expected<std::uint64_t, std::string> clear();
  std::vector<Reply> take_replies();

private:
  struct Job {
    Action action;
    std::uint64_t id;
    std::string prompt;
  };

  std::expected<std::uint64_t, std::string> enqueue(Action action, std::string_view prompt = {});
  void run(std::stop_token stop);

  PromptArchive archive_;
  std::function<void()> wake_;
  std::mutex mutex_;
  std::condition_variable_any changed_;
  std::deque<Job> jobs_;
  std::vector<Reply> replies_;
  std::uint64_t sequence_ = 0;
  bool closing_ = false;
  bool busy_ = false;
  std::jthread worker_;
};

}  // namespace mitten
