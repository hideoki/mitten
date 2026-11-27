#pragma once

#include <span>
#include <stop_token>

#include "agent_config.hpp"

namespace mitten {

std::expected<void, std::string> copy_to_clipboard(std::vector<std::string> command, std::string_view text,
                                                  std::stop_token stop);

}  // namespace mitten
