#include "prompt_editor.hpp"

#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <utility>

#include "interactive_command.hpp"

namespace mitten {
namespace {

constexpr std::size_t MAX_PROMPT_SIZE = 8 * 1024 * 1024;

struct TemporaryDirectory {
  std::filesystem::path path;

  ~TemporaryDirectory() {
    std::error_code error;
    std::filesystem::remove_all(path, error);
  }
};

std::string_view preferred_editor() {
  for (const auto* name : {"VISUAL", "EDITOR"}) {
    if (const auto* editor = std::getenv(name); editor && *editor) return editor;
  }
  return "vi";
}

}  // namespace

std::expected<std::string, std::string> edit_prompt_in_editor(std::string_view draft,
                                                              std::span<const std::string> editor,
                                                              const std::function<void()>& on_wait,
                                                              std::string_view cwd) {
  if (draft.size() > MAX_PROMPT_SIZE) return std::unexpected("The prompt draft exceeds 8 MiB.");
  std::error_code error;
  const auto temporary = std::filesystem::temp_directory_path(error);
  if (error) return std::unexpected("Could not find the temporary directory (" + error.message() + ").");
  const auto base = std::filesystem::absolute(temporary, error);
  if (error) return std::unexpected("Could not resolve the temporary directory (" + error.message() + ").");
  auto name = (base / "mitten-prompt.XXXXXX").string();
  if (!mkdtemp(name.data())) {
    return std::unexpected("Could not create the temporary prompt directory (" +
                           std::generic_category().message(errno) + ").");
  }
  const TemporaryDirectory directory{name};
  const auto file = directory.path / "prompt.md";
  std::ofstream output(file, std::ios::binary);
  output.write(draft.data(), static_cast<std::streamsize>(draft.size()));
  output.close();
  if (!output) return std::unexpected("Could not write the temporary prompt file.");

  AgentCommand command;
  if (editor.empty()) {
    command.argv = {"/bin/sh", "-c", std::string(preferred_editor()) + " \"$@\"", "mitten-editor"};
  } else {
    command.argv.assign(editor.begin(), editor.end());
  }
  command.argv.push_back(file.string());
  if (auto result = run_interactive_command(std::move(command), "Prompt editor", on_wait, cwd); !result) {
    return std::unexpected(std::move(result.error()));
  }

  if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(file, error))) {
    return std::unexpected("The editor did not leave a regular prompt file.");
  }
  const auto size = std::filesystem::file_size(file, error);
  if (error) return std::unexpected("Could not read the edited prompt (" + error.message() + ").");
  if (size > MAX_PROMPT_SIZE) return std::unexpected("The edited prompt exceeds 8 MiB.");
  std::string text(static_cast<std::size_t>(size), '\0');
  std::ifstream input(file, std::ios::binary);
  if (!input.read(text.data(), static_cast<std::streamsize>(size)) || input.peek() != EOF || input.bad()) {
    return std::unexpected("Could not read the complete edited prompt.");
  }
  if (text.contains('\0')) return std::unexpected("The edited prompt must be a text file.");
  return text;
}

}  // namespace mitten
