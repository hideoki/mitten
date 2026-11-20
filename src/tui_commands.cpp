#include <array>
#include <format>
#include <ranges>
#include <utility>

#include "prompt_attachment.hpp"
#include "tui_app.hpp"

namespace mitten::tui {

using namespace ftxui;

namespace {

constexpr std::array LOCAL_COMMANDS{
    CommandSuggestion{"help", "Show keybindings and slash commands"},
    CommandSuggestion{"status", "Show connection and session details"},
    CommandSuggestion{"sessions", "Browse saved sessions"},
    CommandSuggestion{"restart-agent", "Restart the agent and reopen the session", true},
    CommandSuggestion{"new-session", "Start a new conversation in the current directory"},
    CommandSuggestion{"close-session", "Close the current session and keep its history"},
    CommandSuggestion{"config", "Change model, mode and session settings"},
    CommandSuggestion{"tools", "Inspect tool calls, output and diffs"},
    CommandSuggestion{"plan", "Show the agent's execution plan"},
    CommandSuggestion{"snippet", "Insert a saved prompt snippet", true},
    CommandSuggestion{"attach", "Attach a file to the next prompt", true},
    CommandSuggestion{"detach", "Clear attachments from the next prompt"},
    CommandSuggestion{"cancel", "Cancel the current turn"},
    CommandSuggestion{"auth", "List sign-in methods or authenticate with auth ID", true},
    CommandSuggestion{"logout", "Sign out of the agent"},
    CommandSuggestion{"quit", "Exit mitten and stop the agent"},
};

constexpr std::string_view KEY_HELP =
    "Enter sends · C-o inserts a newline\n"
    "C-a/C-e move to line ends · C-b/C-f move the cursor · M-b/M-f move by word\n"
    "C-p/C-n move by line · C-d/C-h delete · C-k cuts to the end of the line · C-y pastes\n"
    "M-v and C-v scroll by page · mouse wheel scrolls by line · M-> follows new output\n"
    "M-x opens local commands · Tab completes a command · C-g or C-c cancels · C-x C-c exits";

}  // namespace

std::vector<CommandSuggestion> Tui::agent_suggestions() const {
  std::vector<CommandSuggestion> matches;
  if (!draft_.starts_with('/') || draft_.find_first_of(" \t\n") != std::string::npos) {
    return matches;
  }
  const auto prefix = std::string_view(draft_).substr(1);
  for (const auto& command : client_.commands()) {
    if (!command.name.empty() && command.name.starts_with(prefix)) {
      matches.push_back({command.name, command.description, command.input.has_value()});
    }
  }
  return matches;
}

void Tui::show_help() {
  std::string help{KEY_HELP};
  help += "\n\nLocal commands (M-x)";
  for (const auto& command : LOCAL_COMMANDS) {
    help += "\n" + std::string(command.name) + "  " + std::string(command.description);
  }
  if (!client_.commands().empty()) {
    help += "\n\nAgent commands";
    for (const auto& command : client_.commands()) {
      help += "\n/" + command.name;
      if (command.input) {
        help += " " + command.input->hint;
      }
      help += "  " + command.description;
    }
  }
  say(std::move(help));
}

void Tui::attach(std::string_view file) {
  if (client_.state() != State::Ready) {
    say("Wait until the agent is ready to attach a file.");
    return;
  }
  const std::filesystem::path path(file);
  auto attachment = prepare_attachment(client_.cwd(), path, client_.supports_images());
  if (!attachment) {
    say(attachment.error());
    return;
  }
  if (attachment->data) {
    constexpr std::size_t MAX_QUEUED_IMAGE_DATA = 6 * 1024 * 1024;
    auto bytes = attachment->data->size();
    for (const auto& queued : attachments_) {
      if (queued.data) bytes += queued.data->size();
    }
    if (bytes > MAX_QUEUED_IMAGE_DATA) {
      say("Too much image data for one prompt. Send or detach the queued images first.");
      return;
    }
  }
  attachments_.push_back(std::move(*attachment));
  say("Queued " + path.filename().string());
}

void Tui::run_local_command(std::string_view command, std::string_view argument) {
  if (command == "quit") {
    screen_.Exit();
  } else if (command == "help") {
    show_help();
  } else if (command == "status") {
    const auto& metadata = client_.session_metadata();
    std::string session;
    if (!client_.session_id().empty()) session = "\nSession  " + std::string(client_.session_id());
    if (metadata.title && !metadata.title->empty()) session += "\nTitle  " + display_text(*metadata.title, false);
    if (metadata.updated_at && !metadata.updated_at->empty()) {
      session += "\nUpdated  " + display_text(*metadata.updated_at, false);
    }
    auto details = "ACP v1 · " + agent_name() + "\n" + std::string(client_.status()) + session + "\n" + context_label(true);
    if (const auto& cost = client_.session_cost()) {
      details += std::format("\nSession cost  {} {}", cost->amount, display_text(cost->currency, false));
    }
    say(std::move(details));
  } else if (command == "restart-agent") {
    restart_agent(argument.substr(0, argument.find_last_not_of(" \t") + 1));
  } else if (command == "new-session") {
    client_.new_session();
  } else if (command == "close-session") {
    client_.close_session();
  } else if (command == "sessions") {
    if (client_.list_sessions(false)) {
      session_browser_.emplace();
    }
  } else if (command == "config") {
    if (client_.state() != State::Ready) {
      say("Wait until the agent is ready to change settings.");
    } else if (client_.config_options().empty()) {
      say("The agent did not provide session settings.");
    } else {
      config_browser_ = ConfigBrowser{client_.config_options(), {}};
    }
  } else if (command == "tools") {
    if (transcript_.tools().empty()) {
      say("No tool calls in this conversation.");
    } else {
      tool_browser_.emplace();
    }
  } else if (command == "plan") {
    std::string summary;
    for (const auto& plan : client_.plans()) {
      if (!summary.empty()) summary += '\n';
      if (!plan.id.empty()) summary += "Plan " + plan.id + '\n';
      if (const auto* entries = std::get_if<std::vector<acp_v1::PlanEntry>>(&plan.content)) {
        for (const auto& entry : *entries) {
          summary += "[" + entry.status + "] " + entry.content + '\n';
        }
      } else {
        const auto& markdown = std::get<acp_v1::PlanMarkdown>(plan.content);
        if (markdown.path) summary += *markdown.path + '\n';
        summary += markdown.content + '\n';
      }
    }
    if (!summary.empty()) summary.pop_back();
    say(summary.empty() ? "The agent has not reported a plan." : std::move(summary));
  } else if (command == "attach") {
    if (argument.empty()) {
      say("Use M-x attach PATH to attach a file to the next prompt.");
    } else {
      attach(argument);
    }
  } else if (command == "detach") {
    attachments_.clear();
  } else if (command == "cancel") {
    client_.cancel();
  } else if (command == "logout") {
    client_.logout();
  } else if (command == "auth") {
    if (!argument.empty()) {
      client_.authenticate(argument.substr(0, argument.find_last_not_of(" \t") + 1));
      return;
    }
    std::string text = "Sign in with the agent before starting mitten.";
    for (const auto& method : client_.auth_methods()) {
      if (!method.type || *method.type == "agent") {
        text += "\nM-x auth " + method.id + "  " + method.name;
      }
    }
    say(std::move(text));
  }
}

void Tui::open_snippet(const std::filesystem::path& path) {
  auto snippet = load_prompt_snippet(path);
  if (!snippet) {
    say(snippet.error());
  } else if (snippet->form.fields.empty()) {
    insert_draft(snippet->text);
  } else {
    snippet_editor_.emplace(std::move(*snippet));
  }
}

std::optional<std::string_view> Tui::snippet_prefix() const {
  const auto separator = palette_query_.find_first_of(" \t");
  const std::string_view query(palette_query_);
  if (separator == std::string::npos || query.substr(0, separator) != "snippet") return std::nullopt;
  return query.substr(separator + 1);
}

std::vector<CommandSuggestion> Tui::local_suggestions() {
  if (const auto prefix = snippet_prefix()) {
    if (!snippet_files_) {
      snippet_files_ = agent_config_directory().and_then(
          [](const auto& directory) { return list_prompt_snippets(directory / "prompts"); });
    }
    std::vector<CommandSuggestion> matches;
    if (*snippet_files_) {
      const auto& files = snippet_files_->value();
      for (auto it = files.lower_bound(*prefix); it != files.end() && it->first.starts_with(*prefix); ++it) {
        matches.push_back({it->first, {}});
      }
    }
    return matches;
  }

  const auto separator = palette_query_.find_first_of(" \t");
  const auto name = std::string_view(palette_query_).substr(0, separator);
  const bool has_argument = palette_query_.find_first_not_of(" \t", separator) != std::string::npos;
  std::vector<CommandSuggestion> matches;
  for (const auto& entry : LOCAL_COMMANDS) {
    if (separator == std::string::npos ? entry.name.starts_with(name)
                                       : entry.name == name && (!has_argument || entry.accepts_argument)) {
      matches.push_back(entry);
    }
  }
  return matches;
}

void Tui::handle_palette(Event event) {
  if (event == Event::Escape || event == Event::CtrlG || event == Event::CtrlC || event == Event::AltX) {
    palette_open_ = false;
    return;
  }
  const bool selecting =
      event == Event::ArrowUp || event == Event::CtrlP || event == Event::ArrowDown || event == Event::CtrlN;
  if (selecting || event == Event::Tab || event == Event::Return) {
    const auto matches = local_suggestions();
    if (matches.empty()) return;
    if (selecting) {
      palette_selected_ = move_selection(event, palette_selected_, static_cast<int>(matches.size()), 1);
    } else {
      const auto& match = matches[palette_selected_];
      const auto separator = palette_query_.find_first_of(" \t");
      if (snippet_prefix()) {
        if (event == Event::Tab) {
          palette_query_ = "snippet " + std::string(match.name);
          palette_cursor_ = static_cast<int>(palette_query_.size());
          palette_selected_ = 0;
        } else {
          palette_open_ = false;
          open_snippet(snippet_files_->value().find(match.name)->second);
        }
      } else if (separator == std::string::npos && (event == Event::Tab || match.name == "snippet")) {
        palette_query_ = match.name;
        if (match.accepts_argument) palette_query_ += ' ';
        palette_cursor_ = static_cast<int>(palette_query_.size());
        palette_selected_ = 0;
      } else if (event == Event::Return) {
        const auto start = palette_query_.find_first_not_of(" \t", separator);
        const auto argument = std::string_view(palette_query_).substr(std::min(start, palette_query_.size()));
        palette_open_ = false;
        run_local_command(match.name, argument);
      }
    }
    return;
  }

  const auto previous = palette_query_;
  if (event == Event::CtrlH) event = Event::Backspace;
  if (event == Event::CtrlD) event = Event::Delete;
  palette_input_->OnEvent(event);
  if (palette_query_ != previous) palette_selected_ = 0;
}

std::string Tui::agent_name() const { return client_.agent().empty() ? command_name_ : std::string(client_.agent()); }

std::string Tui::context_label(bool detailed) const {
  const auto& usage = client_.context_usage();
  if (!usage) {
    return detailed ? "Context usage unavailable" : "Ctx —";
  }
  const auto rate = 100.0 * static_cast<double>(usage->used) / static_cast<double>(usage->size);
  if (detailed) {
    return std::format("Context {:.0f}% ({}/{} tokens)", rate, usage->used, usage->size);
  }
  return std::format("Ctx {:.0f}%", rate);
}

}  // namespace mitten::tui
