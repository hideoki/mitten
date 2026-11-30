#include <array>
#include <charconv>
#include <format>
#include <ftxui/screen/string.hpp>
#include <ranges>
#include <utility>

#include "build_info.hpp"
#include "prompt_attachment.hpp"
#include "prompt_editor.hpp"
#include "tui_app.hpp"

namespace mitten::tui {

using namespace ftxui;

namespace {

constexpr std::array KEY_HELP{
    CommandSuggestion{"Enter", "Send the prompt"},
    CommandSuggestion{"@", "Mention a file from the prompt"},
    CommandSuggestion{"C-o / C-j / Shift-Enter", "Insert a newline (Shift-Enter depends on your terminal)"},
    CommandSuggestion{"?", "Open help from an empty prompt"},
    CommandSuggestion{"C-a / C-e", "Move to the start or end of the line"},
    CommandSuggestion{"C-b / C-f", "Move by character"},
    CommandSuggestion{"M-b / M-f", "Move by word"},
    CommandSuggestion{"Up / Down", "Move by line"},
    CommandSuggestion{"C-p / C-n", "Recall older or newer prompts from the first line"},
    CommandSuggestion{"C-h / C-d", "Delete before or after the cursor"},
    CommandSuggestion{"C-k / C-y", "Cut to the end of the line or paste the last cut"},
    CommandSuggestion{"M-v / C-v", "Scroll a page"},
    CommandSuggestion{"M->", "Follow new output"},
    CommandSuggestion{"C-x t", "Select a heading with Up or Down, then press Enter to toggle it"},
    CommandSuggestion{"M-x", "Open local commands"},
    CommandSuggestion{"Tab", "Complete a command or attachment path"},
};

void help_row(std::vector<Row>& rows, std::string label, std::string_view description, int width, int indent,
              bool summarize = false) {
  const int label_width = string_width(label);
  std::size_t command_bytes = 0;
  if (label_width >= indent || width - indent < 12) {
    rows.push_back({fit_head(std::move(label), width), StyleRole::Plain, true});
    label.clear();
    indent = std::min(2, width - 1);
  } else {
    command_bytes = label.size();
  }
  label.append(indent - string_width(label), ' ');
  const auto first_row = rows.size();
  if (summarize) {
    rows.push_back({label + fit_head(display_text(description, false), width - indent), StyleRole::HintDescription});
  } else {
    wrap(rows, description, width, StyleRole::HintDescription, label);
  }
  if (command_bytes > 0 && first_row < rows.size()) {
    const auto span_length = std::min(command_bytes, rows[first_row].text.size());
    if (span_length > 0) rows[first_row].spans.push_back({0, span_length, StyleRole::HelpCommand});
  }
}

}  // namespace

std::vector<CommandSuggestion> Tui::agent_suggestions() const {
  std::vector<CommandSuggestion> matches;
  if (!draft_.starts_with('/') || draft_.find_first_of(" \t\n") != std::string::npos) {
    return matches;
  }
  const auto prefix = std::string_view(draft_).substr(1);
  for (const auto& command : active_session().commands()) {
    if (!command.name.empty() && command.name.starts_with(prefix)) {
      matches.push_back({command.name, command.description, command.input.has_value()});
    }
  }
  return matches;
}

Element Tui::render_help(int width) {
  auto& view = *help_view_;
  std::vector<Row> rows;
  if (view.debug) {
    append_debug_rows(rows, width);
  } else if (view.agent_commands) {
    rows.push_back({"Agent commands", StyleRole::Heading});
    if (active_session().commands().empty())
      rows.push_back({"The agent has not advertised any commands.", StyleRole::Secondary});
    const int indent = std::min(24, width / 2);
    for (const auto& command : active_session().commands()) {
      if (command.name.empty()) continue;
      auto name = "/" + display_text(command.name, false);
      if (command.input && !command.input->hint.empty()) name += " " + display_text(command.input->hint, false);
      help_row(rows, std::move(name), command.description, width, indent, true);
    }
  } else {
    const int indent = std::min(18, width / 2);
    rows.push_back({"Local commands (M-x)", StyleRole::Heading});
    for (const auto& command : LOCAL_COMMANDS) {
      help_row(rows, std::string(command.name), command.description, width, indent);
    }
    rows.push_back({});
    rows.push_back({"Keybindings", StyleRole::Heading});
    for (const auto& [sequence, command] : keybindings_) {
      if (command == ESCAPE_BINDING) {
        help_row(rows, sequence, "Go back or close the active view", width, indent);
      } else if (const auto context = std::ranges::find(CONTEXT_BINDINGS, command, &ContextBinding::action);
                 context != CONTEXT_BINDINGS.end()) {
        help_row(rows, sequence, context->description, width, indent);
      } else {
        const auto* entry = find_local_command(command);
        help_row(rows, sequence, entry->description, width, indent);
      }
    }
    for (const auto& entry : KEY_HELP) {
      help_row(rows, std::string(entry.name), entry.description, width, indent);
    }
  }
  view.bottom = last_page(rows.size(), pane_height_);
  view.top = std::clamp(view.top, 0, view.bottom);
  return render_rows(rows, view.top, pane_height_);
}

void Tui::attach(std::string_view file) {
  if (!active_session().can_submit()) {
    say("Wait until the agent is ready to attach a file.");
    return;
  }
  const std::filesystem::path path(file);
  auto attachment = prepare_attachment(active_session().cwd(), path, active_session().supports_images());
  if (!attachment) {
    say(attachment.error());
    return;
  }
  if (attachment->data) {
    constexpr std::size_t MAX_QUEUED_BASE64_BYTES = 6 * 1024 * 1024;
    auto bytes = attachment->data->size();
    for (const auto& queued : active_view().attachments) {
      if (queued.data) bytes += queued.data->size();
    }
    if (bytes > MAX_QUEUED_BASE64_BYTES) {
      say("Too much image data for one prompt. Send or detach the queued images first.");
      return;
    }
  }
  active_view().attachments.push_back(std::move(*attachment));
  say("Queued " + path.filename().string());
}

void Tui::retry_prompt(std::string_view argument) {
  argument = argument.substr(0, argument.find_last_not_of(" \t") + 1);
  if (!argument.empty()) {
    std::uint64_t number{};
    const auto [end, error] = std::from_chars(argument.data(), argument.data() + argument.size(), number);
    const bool starts_turn = active_session().state() == State::Ready;
    if (error != std::errc{} || end != argument.data() + argument.size() || !number) {
      say("Use M-x retry-prompt to review the list, or M-x retry-prompt NUMBER to resend one prompt.");
    } else if (report_session_result(manager_.retry_prompt(active_session().target(), number))) {
      if (starts_turn) active_view().transcript.await_prompt();
      say("Retrying prompt " + std::to_string(number) + ".");
    }
    return;
  }
  const auto& prompts = active_session().unanswered_prompts();
  if (prompts.empty()) {
    say("No unanswered prompts.");
    return;
  }
  std::string text = "Unanswered prompts";
  for (const auto& prompt : prompts) {
    text += std::format("\n\n{}  Session {}\n{}", prompt.number, prompt.session_id, prompt.text);
  }
  if (active_session().state() == State::Failed) text += "\n\nUse M-x reopen-session to reconnect.";
  text +=
      "\n\nUse M-x retry-prompt NUMBER in its original session. "
      "If the agent forgot the original key, it may run the prompt again.";
  say(std::move(text));
}

void Tui::request_quit() {
  quit_confirmation_ = std::ranges::any_of(views_, [](const auto& entry) {
    const auto state = entry.second.snapshot->state();
    return state == State::Running || state == State::Cancelling;
  });
  if (!quit_confirmation_) screen_.Exit();
}

void Tui::run_local_command(LocalCommandId command, std::string_view argument) {
  using enum LocalCommandId;
  auto& transcript = active_view().transcript;
  if (command != ToggleDetails && command != Quit) transcript.leave_details();
  const auto set_detail_level = [&](TranscriptDetailLevel level, std::string_view label) {
    transcript.set_detail_level(level);
    binding_notice_ = "Transcript details · " + std::string(label);
  };
  switch (command) {
    case Quit:
      request_quit();
      break;
    case Help:
    case AgentCommands:
      help_view_ = HelpView{.agent_commands = command == AgentCommands};
      break;
    case BuildInfo:
      say(std::string(build_info()));
      break;
    case CopyReply:
    case CopyCode: {
      const bool code = command == CopyCode;
      if (const auto text = transcript.reply_text(code))
        copy_transcript_text(*text);
      else
        binding_notice_ = code ? "No fenced code block to copy" : "No agent reply to copy";
      break;
    }
    case DebugInfo:
      show_debug_info();
      break;
    case StartEventTrace:
    case StopEventTrace:
      set_event_trace_enabled(command == StartEventTrace);
      break;
    case DumpEventTrace:
      dump_event_trace(argument);
      break;
    case ClearPromptHistory:
      clear_prompt_history();
      break;
    case Status: {
      const auto& metadata = active_session().session_metadata();
      std::string session;
      if (!active_session().session_id().empty()) session = "\nSession  " + std::string(active_session().session_id());
      if (metadata.title && !metadata.title->empty()) session += "\nTitle  " + display_text(*metadata.title, false);
      if (metadata.updated_at && !metadata.updated_at->empty()) {
        session += "\nUpdated  " + display_text(*metadata.updated_at, false);
      }
      auto details = std::format("ACP v{} · {}\n{}{}\n{}", active_session().protocol_version(), agent_name(),
                                 active_session().status(), session, context_label(true));
      if (const auto& cost = active_session().session_cost()) {
        details += std::format("\nSession cost  {} {}", cost->amount, display_text(cost->currency, false));
      }
      say(std::move(details));
      break;
    }
    case RestartAgent:
      restart_agent(argument.substr(0, argument.find_last_not_of(" \t") + 1));
      break;
    case RetryPrompt:
      retry_prompt(argument);
      break;
    case NewSession:
      open_buffer(argument);
      break;
    case NewSessionWithOptions:
    case NewSessionWithRoots:
      edit_new_workspace(argument);
      break;
    case CloseSession:
      close_buffer(highlighted_buffer());
      break;
    case SwitchSession:
    case SwitchSessionWithOptions:
      show_buffers(command == SwitchSessionWithOptions);
      break;
    case ReopenSession:
    case ReopenSessionWithOptions:
    case ReopenSessionWithRoots:
      reopen_buffer(command != ReopenSession);
      break;
    case Sessions:
      show_catalog();
      break;
    case CycleMode:
      handle_agent_setting_shortcut(true);
      break;
    case SessionSettings:
      if (active_session().state() != State::Ready) {
        say("Wait until the agent is ready to change settings.");
      } else if (active_session().config_options().empty()) {
        say("The agent did not provide session settings.");
      } else {
        active_view().config_browser = ConfigBrowser{active_session().config_options()};
      }
      break;
    case Tools:
      if (active_view().transcript.tools().empty()) {
        say("No tool calls in this conversation.");
      } else {
        active_view().tool_browser.emplace();
      }
      break;
    case Background:
      if (active_session().protocol_version() == 2) {
        active_view().tool_browser = ToolBrowser{.background_only = true, .selection = {}, .details = {}};
      } else {
        say("Background work is reported by ACP v2 agents.");
      }
      break;
    case CycleAllDetails:
      switch (transcript.detail_level()) {
        case TranscriptDetailLevel::Compact:
          set_detail_level(TranscriptDetailLevel::Expanded, "expanded");
          break;
        case TranscriptDetailLevel::Expanded:
          set_detail_level(TranscriptDetailLevel::Collapsed, "collapsed");
          break;
        case TranscriptDetailLevel::Collapsed:
          set_detail_level(TranscriptDetailLevel::Compact, "compact");
          break;
      }
      break;
    case ExpandAllDetails:
      set_detail_level(TranscriptDetailLevel::Expanded, "expanded");
      break;
    case CollapseAllDetails:
      set_detail_level(TranscriptDetailLevel::Collapsed, "collapsed");
      break;
    case CompactAllDetails:
      set_detail_level(TranscriptDetailLevel::Compact, "compact");
      break;
    case ToggleDetails:
      if (!transcript.select_details()) binding_notice_ = "No expandable headings";
      break;
    case Links:
      active_view().link_browser = LinkBrowser{.links = active_view().transcript.file_links()};
      break;
    case Plan: {
      std::string summary;
      for (const auto& plan : active_session().plans()) {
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
      break;
    }
    case EditPrompt:
      edit_prompt();
      break;
    case Attach:
      if (argument.empty()) {
        say("Use M-x attach PATH to attach a file to the next prompt.");
      } else {
        attach(argument);
      }
      break;
    case Attachments:
      active_view().attachment_selection = 0;
      break;
    case Detach:
      active_view().attachments.clear();
      break;
    case Cancel:
      if (auto result = manager_.cancel_turn(active_session().target()); !result) say(std::move(result.error()));
      break;
    case Logout:
      if (auto result = manager_.logout(active_session().target()); !result) say(std::move(result.error()));
      break;
    case Auth:
      authenticate(argument.substr(0, argument.find_last_not_of(" \t") + 1));
      break;
    case Snippet:
      palette_query_ = std::string(local_command(Snippet).name) + ' ';
      palette_cursor_ = static_cast<int>(palette_query_.size());
      palette_selected_ = 0;
      break;
    case Count:
      std::unreachable();
  }
}

void Tui::open_snippet(const std::filesystem::path& path) {
  auto snippet = load_prompt_snippet(path);
  if (!snippet) {
    say(snippet.error());
  } else if (snippet->form.fields.empty()) {
    auto expanded = expand_prompt_snippet(*snippet, snippet_context());
    if (expanded)
      insert_draft(*expanded);
    else
      say(std::move(expanded.error()));
  } else {
    active_view().snippet_editor.emplace(std::move(*snippet));
  }
}

PromptSnippetContext Tui::snippet_context() const {
  auto context = active_session().snippet_context();
  if (!active_handle_ && command_.preset_name) context.preset_name = *command_.preset_name;
  return context;
}

void Tui::edit_prompt() {
  const auto handle = active_handle_;
  const auto operation = ++active_view().edited;
  const auto original = draft_;
  const auto cwd = std::string(active_session().cwd());
  std::expected<std::string, std::string> edited;
  with_external_terminal([&] { edited = edit_prompt_in_editor(original, settings_.editor, {}, cwd); },
                         ExternalScreen::KeepVisible);
  const auto found = views_.find(handle);
  if (found == views_.end() || found->second.edited != operation) return;
  auto& buffer = found->second;
  if (!edited) {
    buffer.welcome.reset();
    buffer.transcript.add(Message{Message::Role::System, std::move(edited.error())});
    return;
  }
  auto& draft = handle == active_handle_ ? draft_ : buffer.draft;
  auto& cursor = handle == active_handle_ ? cursor_ : buffer.cursor;
  if (draft == original && *edited != original) {
    draft = std::move(*edited);
    cursor = static_cast<int>(draft.size());
  }
}

std::optional<std::string_view> Tui::snippet_prefix() const {
  if (palette_mode_ == PaletteMode::Recovery) return std::nullopt;
  const auto separator = palette_query_.find_first_of(" \t");
  const std::string_view query(palette_query_);
  if (separator == std::string::npos || query.substr(0, separator) != local_command(LocalCommandId::Snippet).name)
    return std::nullopt;
  return query.substr(separator + 1);
}

void Tui::open_palette(std::string query, PaletteMode mode) {
  close_palette();
  active_view().transcript.leave_details();
  if (active_view().welcome) active_view().welcome->selected.reset();
  palette_query_ = std::move(query);
  palette_cursor_ = static_cast<int>(palette_query_.size());
  palette_selected_ = 0;
  snippet_files_.reset();
  palette_mode_ = mode;
  palette_placeholder_ = mode == PaletteMode::FileMention ? "" : "Local command";
  palette_open_ = true;
  if (mode == PaletteMode::FileMention) update_mention_matches(true);
}

void Tui::close_palette() {
  if (palette_open_ && palette_mode_ == PaletteMode::FileMention) workspace_file_search_.cancel();
  palette_open_ = false;
}

void Tui::update_mention_matches(bool new_palette) {
  if (new_palette) mention_keys_.clear();
  workspace_file_search_.request(active_session().cwd(), active_session().additional_directories(), palette_query_,
                                 new_palette);
  mention_matches_.clear();
  mention_search_pending_ = true;
  mention_selection_moved_ = false;
  palette_selected_ = 0;
}

bool Tui::replay_mention_keys() {
  bool replayed = false;
  while (palette_open_ && palette_mode_ == PaletteMode::FileMention && !mention_search_pending_ &&
         !mention_keys_.empty()) {
    auto event = std::move(mention_keys_.front());
    mention_keys_.pop_front();
    handle_palette(std::move(event));
    replayed = true;
  }
  return replayed;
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

  const LocalCommandQuery query(palette_query_);
  const auto scope = palette_mode_ == PaletteMode::Recovery ? LocalCommandScope::Recovery : LocalCommandScope::Commands;
  std::vector<CommandSuggestion> matches;
  for (const auto& command : LOCAL_COMMANDS) {
    if (query.matches(command, scope))
      matches.push_back({command.name, command.description, command.accepts_argument()});
  }
  return matches;
}

void Tui::handle_palette(Event event) {
  if (event == Event::Escape || event == Event::CtrlC || event == Event::AltX) {
    close_palette();
    return;
  }
  const bool selecting =
      event == Event::ArrowUp || event == Event::CtrlP || event == Event::ArrowDown || event == Event::CtrlN;
  if (palette_mode_ == PaletteMode::FileMention) {
    if (mention_search_pending_ && (selecting || event == Event::Tab || event == Event::Return)) {
      constexpr std::size_t MAX_PENDING_KEYS = 32;
      if (mention_keys_.size() < MAX_PENDING_KEYS) mention_keys_.push_back(std::move(event));
      return;
    }
    const auto complete_selection = [&] {
      palette_query_ = mention_matches_[palette_selected_];
      palette_cursor_ = static_cast<int>(palette_query_.size());
      update_mention_matches();
    };
    if (event == Event::Return) {
      if (palette_query_.empty() && mention_matches_.empty()) return;
      auto reference = format_file_mention(active_session().cwd(), palette_query_);
      const bool use_selection = !mention_matches_.empty() && (mention_selection_moved_ || !reference);
      if (use_selection) {
        reference = format_file_mention(active_session().cwd(), mention_matches_[palette_selected_]);
      }
      if (!reference) {
        say(reference.error());
      } else if (use_selection && mention_matches_[palette_selected_].ends_with('/')) {
        complete_selection();
      } else {
        insert_draft(*reference);
        close_palette();
      }
      return;
    }
    if (palette_query_.empty() && event == Event::Character('@')) {
      insert_draft("@");
      close_palette();
      return;
    }
    if (selecting || event == Event::Tab) {
      if (mention_matches_.empty()) return;
      if (selecting) {
        palette_selected_ = move_selection(event, palette_selected_, static_cast<int>(mention_matches_.size()), 1);
        mention_selection_moved_ = true;
      } else {
        complete_selection();
      }
      return;
    }
  } else if (selecting || event == Event::Tab || event == Event::Return) {
    const auto matches = local_suggestions();
    if (matches.empty()) return;
    if (selecting) {
      palette_selected_ = move_selection(event, palette_selected_, static_cast<int>(matches.size()), 1);
    } else {
      const auto& match = matches[palette_selected_];
      if (snippet_prefix()) {
        if (event == Event::Tab) {
          palette_query_ = std::string(local_command(LocalCommandId::Snippet).name) + ' ' + std::string(match.name);
          palette_cursor_ = static_cast<int>(palette_query_.size());
          palette_selected_ = 0;
        } else {
          close_palette();
          open_snippet(snippet_files_->value().find(match.name)->second);
        }
      } else if (const auto* command = find_local_command(match.name)) {
        const LocalCommandQuery query(palette_query_);
        if (query.separator == std::string_view::npos && event == Event::Tab) {
          palette_query_ = command->name;
          if (command->accepts_argument()) palette_query_ += ' ';
          palette_cursor_ = static_cast<int>(palette_query_.size());
          palette_selected_ = 0;
        } else if (event == Event::Return) {
          if (command->argument != LocalCommandArgument::Snippet) close_palette();
          run_local_command(command->id, query.argument);
        }
      }
    }
    return;
  }

  const auto previous = palette_query_;
  if (!handle_text_editing(event, {palette_query_, palette_cursor_, palette_input_})) palette_input_->OnEvent(event);
  if (palette_query_ != previous) {
    if (palette_mode_ == PaletteMode::FileMention) {
      mention_keys_.clear();
      update_mention_matches();
    } else {
      palette_selected_ = 0;
    }
  }
}

std::string Tui::agent_name(const SessionSnapshot& snapshot) const {
  return snapshot.agent().empty() ? command_.argv.front() : std::string(snapshot.agent());
}

std::string Tui::context_label(bool detailed) const {
  const auto& usage = active_session().context_usage();
  if (!usage) {
    return detailed ? "Context usage unavailable" : "";
  }
  const auto rate = 100.0 * static_cast<double>(usage->used) / static_cast<double>(usage->size);
  if (detailed) {
    return std::format("Context {:.0f}% ({}/{} tokens)", rate, usage->used, usage->size);
  }
  return std::format("Context {:.0f}%", rate);
}

}  // namespace mitten::tui
