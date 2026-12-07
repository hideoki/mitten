#pragma once

#include <expected>
#include <filesystem>
#include <string>
#include <string_view>

namespace mitten {

// Reads a startup prompt to EOF. Regular files, FIFOs, and process-substitution
// paths such as /dev/fd/N are read the same way.
std::expected<std::string, std::string> read_prompt_file(const std::filesystem::path& path);

// A prompt that would not be submitted from the prompt input.
bool blank_prompt(std::string_view text);

}  // namespace mitten
