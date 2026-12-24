#include "keybindings.hpp"

#include <algorithm>
#include <glaze/yaml/read.hpp>

#include "tui_commands.hpp"

namespace mitten::tui {

namespace config {

struct KeybindingFile {
  NamedValues bindings;
};

}  // namespace config

namespace {

static_assert(!find_local_command(ESCAPE_BINDING));
static_assert(std::ranges::none_of(CONTEXT_BINDINGS, [](const auto& binding) {
  return find_local_command(binding.action) != nullptr;
}));

bool valid_stroke(std::string_view stroke, bool allow_printable) {
  if (stroke.empty()) return false;
  if (stroke == "Shift-Tab") return true;
  if (allow_printable && stroke.size() == 1 && stroke.front() >= '!' && stroke.front() <= '~') return true;
  if (stroke.size() == 3 && (stroke.starts_with("C-") || stroke.starts_with("M-"))) {
    return stroke.back() >= 'a' && stroke.back() <= 'z';
  }
  return stroke.starts_with('F') && ((stroke.size() == 2 && stroke.back() >= '1' && stroke.back() <= '9') ||
                                     stroke == "F10" || stroke == "F11" || stroke == "F12");
}

bool valid_sequence(std::string_view sequence) {
  constexpr std::string_view RESERVED_KEYS[]{
      "C-a", "C-b", "C-d", "C-e", "C-f", "C-g", "C-h", "C-i", "C-j", "C-k",
      "C-m", "C-n", "C-o", "C-p", "C-y", "C-z", "M-b", "M-f", "M-x",
  };
  const auto separator = sequence.find(' ');
  const auto first = sequence.substr(0, separator);
  if (!valid_stroke(first, false) || std::ranges::contains(RESERVED_KEYS, first)) return false;
  if (separator == std::string_view::npos) return first != TURN_CANCEL_PREFIX;
  const auto second = sequence.substr(separator + 1);
  return second != "C-g" && second != "C-z" && valid_stroke(second, true);
}

NamedValues local_keybindings() {
  using enum LocalCommandId;
  return {{"C-g", std::string(ESCAPE_BINDING)},
          {"C-c n", std::string(local_command(NewSession).name)},
          {"C-c o", std::string(local_command(NewSessionWithOptions).name)},
          {std::string(SESSION_SWITCH_SEQUENCE), std::string(local_command(SwitchSession).name)},
          {std::string(SESSION_CLOSE_SEQUENCE), std::string(local_command(CloseSession).name)},
          {"C-c r", std::string(local_command(RenameSession).name)},
          {"C-c u", std::string(local_command(ReopenSession).name)},
          {"C-x w", std::string(local_command(CopyReply).name)},
          {"C-x C-w", std::string(local_command(CopyCode).name)},
          {"C-x u", std::string(local_command(Tools).name)},
          {"C-x l", std::string(local_command(Links).name)},
          {"C-x t", std::string(local_command(ToggleDetails).name)},
          {"C-x C-e", std::string(local_command(EditPrompt).name)},
          {"C-x C-c", std::string(local_command(Quit).name)},
          {"C-c c", std::string(local_command(SessionSettings).name)},
          {"C-c i", std::string(local_command(Status).name)},
          {"C-c m", std::string(local_command(CycleMode).name)},
          {std::string(TURN_CANCEL_SEQUENCE), std::string(local_command(Cancel).name)}};
}

void add_context_defaults(NamedValues& bindings, const NamedValues& overrides) {
  const auto add = [&](std::string_view key, std::string_view action) {
    if (overrides.contains(key)) return;
    const auto prefix = std::string(key) + ' ';
    const auto first_chord = bindings.lower_bound(prefix);
    if (first_chord == bindings.end() || !first_chord->first.starts_with(prefix)) {
      bindings.emplace(key, action);
    }
  };
  for (const auto& binding : CONTEXT_BINDINGS) {
    if (!binding.key.empty()) add(binding.key, binding.action);
  }
  add("Shift-Tab", local_command(LocalCommandId::CycleAllDetails).name);
}

}  // namespace

NamedValues default_keybindings() {
  auto bindings = local_keybindings();
  add_context_defaults(bindings, {});
  return bindings;
}

std::expected<NamedValues, std::string> load_keybindings(const std::filesystem::path& directory) {
  const auto path = directory / "keybindings.yml";
  std::error_code error;
  const auto status = std::filesystem::symlink_status(path, error);
  if (error == std::errc::no_such_file_or_directory || (!error && !std::filesystem::exists(status))) {
    return default_keybindings();
  }
  if (error) return std::unexpected("Could not check keybindings.yml (" + error.message() + ")");

  config::KeybindingFile file;
  std::string contents;
  if (const auto read_error = glz::read_file_yaml(file, path.string(), contents)) {
    return std::unexpected("Could not read keybindings.yml (" + glz::format_error(read_error.ec) + ")");
  }
  auto bindings = local_keybindings();
  for (const auto& [sequence, configured_command] : file.bindings) {
    const std::string_view command =
        configured_command == "config" ? local_command(LocalCommandId::SessionSettings).name : configured_command;
    const bool valid = sequence == "C-g" ? command.empty() || command == ESCAPE_BINDING : valid_sequence(sequence);
    if (!valid) return std::unexpected("Invalid key sequence in keybindings.yml: " + sequence);
    if (command.empty()) {
      bindings.erase(sequence);
    } else if (command == ESCAPE_BINDING || std::ranges::contains(CONTEXT_BINDINGS, command, &ContextBinding::action)) {
      bindings.insert_or_assign(sequence, std::string(command));
    } else if (const LocalCommandQuery query(command); const auto* local = find_local_command(query.name)) {
      if (!query.matches(*local, LocalCommandScope::Commands)) {
        return std::unexpected("Unexpected argument in keybindings.yml for " + sequence);
      }
      auto action = std::string(local->name);
      if (!query.argument.empty()) action.append(" ").append(query.argument);
      bindings.insert_or_assign(sequence, std::move(action));
    } else {
      return std::unexpected("Unknown command in keybindings.yml for " + sequence);
    }
  }
  for (const auto& [sequence, command] : bindings) {
    if (const auto separator = sequence.find(' ');
        separator != std::string::npos && bindings.contains(std::string_view(sequence).substr(0, separator))) {
      return std::unexpected("Key sequence conflicts with its prefix in keybindings.yml: " + sequence);
    }
  }
  add_context_defaults(bindings, file.bindings);
  return bindings;
}

}  // namespace mitten::tui
