#include "prompt_file.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <system_error>

#include "file_descriptor.hpp"

namespace mitten {

namespace {

std::string read_error(const std::filesystem::path& path, int error) {
  return "Could not read the prompt file " + path.string() + ": " + std::system_category().message(error);
}

}  // namespace

std::expected<std::string, std::string> read_prompt_file(const std::filesystem::path& path) {
  // Use POSIX reads so pipes are consumed to EOF and errors keep their errno.
  FileDescriptor file;
  do {
    file.reset(open(path.c_str(), O_RDONLY | O_CLOEXEC));
  } while (file.get() == -1 && errno == EINTR);
  if (file.get() == -1) return std::unexpected(read_error(path, errno));

  std::string text;
  std::array<char, 65536> buffer;
  while (true) {
    const auto count = read(file.get(), buffer.data(), buffer.size());
    if (count == 0) return text;
    if (count < 0) {
      if (errno == EINTR) continue;
      return std::unexpected(read_error(path, errno));
    }
    text.append(buffer.data(), static_cast<std::size_t>(count));
  }
}

bool blank_prompt(std::string_view text) { return text.find_first_not_of(" \r\n\t") == std::string_view::npos; }

}  // namespace mitten
