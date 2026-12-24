#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <span>

#include "agent_config.hpp"

namespace mitten {

std::vector<std::string> desktop_open_command(std::span<const std::string> configured, std::string target);

class BackgroundOpeners {
public:
  struct Failure {
    std::uint64_t operation;
    std::string message;
  };

  explicit BackgroundOpeners(std::function<void()> wake);
  ~BackgroundOpeners();
  BackgroundOpeners(const BackgroundOpeners&) = delete;
  BackgroundOpeners& operator=(const BackgroundOpeners&) = delete;

  std::expected<void, std::string> open(AgentCommand command, std::string_view cwd, std::uint64_t operation);
  std::vector<Failure> take_failures();

private:
  struct State;
  std::shared_ptr<State> state_;
};

}  // namespace mitten
