#pragma once

#include <expected>
#include <functional>
#include <span>
#include <string>
#include <string_view>

namespace mitten {

std::expected<std::string, std::string> edit_prompt_in_editor(std::string_view draft,
                                                              std::span<const std::string> editor = {},
                                                              const std::function<void()>& on_wait = {},
                                                              std::string_view cwd = {});

}  // namespace mitten
