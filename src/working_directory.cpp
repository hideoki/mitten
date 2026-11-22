#include "working_directory.hpp"

#include <array>
#include <fstream>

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

}  // namespace mitten
