#pragma once

#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace mitten {

std::expected<std::filesystem::path, std::string> prompt_state_directory();

class PromptArchive {
public:
  explicit PromptArchive(std::filesystem::path directory);

  std::expected<std::vector<std::string>, std::string> load() const;
  std::expected<void, std::string> record(std::string_view prompt) const;
  std::expected<void, std::string> clear() const;

private:
  enum class Action { Read, Append, Clear };
  std::expected<std::vector<std::string>, std::string> access(Action action, std::string_view prompt = {}) const;
  std::filesystem::path directory_;
};

}  // namespace mitten
