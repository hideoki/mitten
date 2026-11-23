#pragma once

#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <system_error>

#include "agent_config.hpp"

extern char** environ;

namespace mitten::process {

inline void check_error(int error, const std::string& operation) {
  if (error != 0) {
    throw std::system_error(error, std::generic_category(), operation);
  }
}

inline void check_syscall(int result, const char* operation) {
  if (result == -1) {
    check_error(errno, operation);
  }
}

struct SpawnOptions {
  posix_spawn_file_actions_t files;
  posix_spawnattr_t attributes;

  SpawnOptions() {
    check_error(posix_spawn_file_actions_init(&files), "Initialize agent file actions");
    const int error = posix_spawnattr_init(&attributes);
    if (error != 0) {
      posix_spawn_file_actions_destroy(&files);
      check_error(error, "Initialize agent spawn attributes");
    }
  }

  SpawnOptions(const SpawnOptions&) = delete;
  SpawnOptions& operator=(const SpawnOptions&) = delete;

  ~SpawnOptions() {
    posix_spawn_file_actions_destroy(&files);
    posix_spawnattr_destroy(&attributes);
  }

  void set_flags(short flags) {
#if defined(__APPLE__)
    flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#elif defined(__linux__)
    check_error(posix_spawn_file_actions_addclosefrom_np(&files, STDERR_FILENO + 1),
                "Close inherited agent file descriptors");
#endif
    check_error(posix_spawnattr_setflags(&attributes, flags), "Set agent spawn flags");
  }

  pid_t spawn(AgentCommand& command) {
    std::vector<char*> argv;
    for (auto& arg : command.argv) argv.push_back(arg.data());
    argv.push_back(nullptr);

    std::vector<char*> env;
    std::vector<std::string> overrides;
    if (!command.env.empty()) {
      for (auto entry = environ; *entry; ++entry) {
        const std::string_view variable(*entry);
        if (!command.env.contains(variable.substr(0, variable.find('=')))) env.push_back(*entry);
      }
      overrides.reserve(command.env.size());
      for (const auto& [key, value] : command.env) {
        overrides.push_back(key + "=" + value);
        env.push_back(overrides.back().data());
      }
      env.push_back(nullptr);
    }

    pid_t pid = -1;
    check_error(posix_spawnp(&pid, argv.front(), &files, &attributes, argv.data(), env.empty() ? environ : env.data()),
                "Start " + command.argv.front());
    return pid;
  }
};

inline std::string process_status(int status) {
  if (WIFEXITED(status)) {
    return "exit " + std::to_string(WEXITSTATUS(status));
  }
  if (WIFSIGNALED(status)) {
    return "signal " + std::to_string(WTERMSIG(status));
  }
  return "unknown exit status";
}

}  // namespace mitten::process
