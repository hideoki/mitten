#pragma once

#include <expected>
#include <string>
#include <string_view>

namespace mitten {

std::expected<std::string, std::string> edit_prompt_in_editor(std::string_view draft, std::string_view editor = {});

}  // namespace mitten
