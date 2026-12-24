#include <array>
#include <charconv>
#include <format>
#include <ftxui/screen/string.hpp>
#include <ranges>
#include <utility>

#include "prompt_attachment.hpp"
#include "prompt_editor.hpp"
#include "tui_app.hpp"

namespace mitten::tui {

using namespace ftxui;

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

void Tui::attach(std::string_view file) {
  if (reject_locked_prompt()) return;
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
  if (active_session().unanswered_prompts().empty()) {
    binding_notice_ = "No unanswered prompts";
    return;
  }
  open_information(InformationView::Kind::UnansweredPrompts);
}

void Tui::request_quit() {
  quit_confirmation_ = settings_.always_confirm_quit || std::ranges::any_of(views_, [](const auto& entry) {
                         return entry.first && entry.second.snapshot && entry.second.unfinished_work();
                       });
  if (!quit_confirmation_) screen_.Exit();
}

void Tui::run_local_command(LocalCommandId command, std::string_view argument) {
  using enum LocalCommandId;
  auto& transcript = active_view().transcript;
  if ((command == Attachments || command == Detach || command == Snippet || command == RetryPrompt) &&
      reject_locked_prompt())
    return;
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
      open_information(command == Help ? InformationView::Kind::Help : InformationView::Kind::AgentCommands);
      break;
    case BuildInfo:
      open_information(InformationView::Kind::BuildInfo);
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
    case Status:
      open_information(InformationView::Kind::Status);
      break;
    case RestartAgent:
      restart_agent(argument.substr(0, argument.find_last_not_of(" \t") + 1));
      break;
    case RetryPrompt:
      retry_prompt(argument);
      break;
    case SchedulePrompt:
      edit_schedule();
      break;
    case CancelScheduledPrompt:
      cancel_schedule();
      break;
    case NewSession:
      open_buffer(expand_session_path(argument));
      break;
    case NewSessionWithOptions:
      edit_new_workspace(expand_session_path(argument));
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
      reopen_buffer(command != ReopenSession);
      break;
    case RenameSession:
      if (active_handle_) {
        edit_title(&active_session(), active_session().session_id(), active_session().cwd(),
                   active_session().session_metadata().title);
      } else {
        binding_notice_ = "There is no open session to rename.";
      }
      break;
    case CycleMode:
      handle_agent_setting_shortcut(true);
      break;
    case SessionSettings:
      if (settings_available()) {
        active_view().config_browser = ConfigBrowser{active_session().config_options(),
                                                     static_cast<int>(active_session().config_options().size())};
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
    case Plan:
      open_information(InformationView::Kind::Plan);
      break;
    case Quota:
      open_information(InformationView::Kind::Quota);
      // Each opening refreshes the snapshot. Agent notifications keep it current while the view stays open.
      if (active_session().quota()) {
        if (auto result = manager_.refresh_quota(active_session().target()); !result) say(std::move(result.error()));
      }
      break;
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
    case Launcher:
    case Snippet:
      if (!argument.empty()) {
        if (command == Snippet) {
          open_snippet(argument);
        } else if (const auto found = settings_.launchers.find(argument); found != settings_.launchers.end()) {
          launch(found->second);
        } else {
          binding_notice_ = "Launcher '" + display_text(argument, false) + "' was not found";
        }
        break;
      }
      palette_query_ = std::string(local_command(command).name) + ' ';
      palette_cursor_ = static_cast<int>(palette_query_.size());
      palette_selected_ = 0;
      break;
    case Count:
      std::unreachable();
  }
}

void Tui::open_snippet(std::string_view name) {
  if (reject_locked_prompt()) return;
  auto snippet = config_directory_.and_then(
      [&](const auto& directory) { return load_named_prompt_snippet(directory / "prompts", name); });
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
  if (reject_locked_prompt()) return;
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

std::optional<LocalCommandId> Tui::name_completion() const {
  if (palette_mode_ != PaletteMode::Commands) return std::nullopt;
  const LocalCommandQuery query(palette_query_);
  if (query.separator == std::string_view::npos) return std::nullopt;
  const auto* command = find_local_command(query.name);
  if (!command || command->argument != LocalCommandArgument::Name) return std::nullopt;
  return command->id;
}

void Tui::open_palette(std::string query, PaletteMode mode) {
  close_palette();
  active_view().transcript.leave_details();
  palette_query_ = std::move(query);
  palette_cursor_ = static_cast<int>(palette_query_.size());
  palette_selected_ = 0;
  snippet_files_.reset();
  palette_mode_ = mode;
  palette_command_line_ = false;
  palette_display_ = palette_offers_display();
  palette_selection_stale_ = false;
  palette_placeholder_ = mode == PaletteMode::FileMention ? "" : "Local command";
  palette_open_ = true;
  if (mode == PaletteMode::FileMention) update_mention_matches(true);
}

void Tui::close_palette() {
  if (directory_query_ || (palette_open_ && palette_mode_ == PaletteMode::FileMention)) workspace_file_search_.cancel();
  directory_query_.reset();
  directory_choices_.reset();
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

bool Tui::palette_offers_display() const { return active_session().permission() || active_session().elicitation(); }

void Tui::sync_palette_candidates() {
  if (palette_open_ && palette_mode_ == PaletteMode::Commands) {
    const LocalCommandQuery query(palette_query_);
    const auto* command = find_local_command(query.name);
    if (command && command->argument == LocalCommandArgument::Directory && query.separator != std::string_view::npos) {
      if (directory_query_ != query.argument) {
        directory_query_ = query.argument;
        directory_choices_.reset();
        palette_selected_ = 0;
        workspace_file_search_.request_directories(active_session().cwd(), *directory_query_);
      }
      return;
    }
    if (directory_query_) {
      workspace_file_search_.cancel();
      directory_query_.reset();
      directory_choices_.reset();
      palette_selected_ = 0;
    }
  }
  const bool display = palette_offers_display();
  if (!palette_open_ || palette_mode_ == PaletteMode::FileMention || display == palette_display_) return;
  const auto names = [](const std::vector<CommandSuggestion>& suggestions) {
    std::vector<std::string_view> result;
    for (const auto& suggestion : suggestions) result.push_back(suggestion.name);
    return result;
  };
  palette_selected_ = reselect_by_name(names(local_suggestions(palette_display_)), palette_selected_,
                                       names(local_suggestions(display)));
  palette_display_ = display;
  palette_selection_stale_ = true;
}

int Tui::directory_choice_count() const {
  if (!directory_choices_) return 0;
  return static_cast<int>(directory_choices_->worktrees.size() + directory_choices_->matches.size());
}

CommandSuggestion Tui::directory_choice(int index) const {
  const auto& trees = directory_choices_->worktrees;
  if (index >= std::ssize(trees)) return {directory_choices_->matches[index - trees.size()], {}};
  const auto& tree = trees[index];
  if (!tree.branch.empty())
    return {.name = tree.path, .description = tree.branch, .description_role = StyleRole::GitBranch};
  return {.name = tree.path,
          .description = tree.detached ? "detached HEAD" : "(unknown)",
          .description_role = StyleRole::Plain};
}

std::vector<CommandSuggestion> Tui::local_suggestions(bool display) {
  const LocalCommandQuery query(palette_query_);
  const auto matching_names = [&](const auto& entries) {
    const auto prefix = std::string_view(palette_query_).substr(query.separator + 1);
    std::vector<CommandSuggestion> matches;
    for (auto it = entries.lower_bound(prefix); it != entries.end() && it->first.starts_with(prefix); ++it)
      matches.push_back({it->first, {}});
    return matches;
  };
  const auto completion = name_completion();
  if (completion == LocalCommandId::Launcher) return matching_names(settings_.launchers);
  if (completion == LocalCommandId::Snippet) {
    if (!snippet_files_) {
      snippet_files_ = config_directory_.and_then(
          [](const auto& directory) { return list_prompt_snippets(directory / "prompts"); });
    }
    if (*snippet_files_) return matching_names(snippet_files_->value());
    return {};
  }

  const auto scope = palette_mode_ == PaletteMode::Recovery ? LocalCommandScope::Recovery : LocalCommandScope::Commands;
  std::vector<CommandSuggestion> matches;
  const auto* named =
      palette_command_line_ && scope == LocalCommandScope::Commands ? find_vi_command(palette_query_) : nullptr;
  if (named) matches.push_back({named->name, named->description, named->accepts_argument()});
  for (const auto& command : LOCAL_COMMANDS) {
    if (&command != named && query.matches(command, scope, display))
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
    // Act only on a selection that has been drawn with the current candidates.
    sync_palette_candidates();
    if (directory_query_ && event == Event::Return) {
      const LocalCommandQuery query(palette_query_);
      close_palette();
      run_local_command(find_local_command(query.name)->id, query.argument);
      return;
    }
    if (palette_selection_stale_) return;
    const auto matches = directory_query_ ? std::vector<CommandSuggestion>{} : local_suggestions();
    const int count = directory_query_ ? directory_choice_count() : static_cast<int>(matches.size());
    if (count == 0) return;
    if (selecting) {
      palette_selected_ = move_selection(event, palette_selected_, count, 1);
    } else {
      const auto match = directory_query_ ? directory_choice(palette_selected_) : matches[palette_selected_];
      if (directory_query_) {
        palette_query_ = std::string(LocalCommandQuery(palette_query_).name) + ' ' + std::string(match.name);
        palette_cursor_ = static_cast<int>(palette_query_.size());
        palette_selected_ = 0;
      } else if (const auto completion = name_completion()) {
        if (event == Event::Tab) {
          palette_query_ = std::string(local_command(*completion).name) + ' ' + std::string(match.name);
          palette_cursor_ = static_cast<int>(palette_query_.size());
          palette_selected_ = 0;
        } else {
          close_palette();
          run_local_command(*completion, match.name);
        }
      } else if (const auto* command = find_local_command(match.name)) {
        const LocalCommandQuery query(palette_query_);
        if (query.separator == std::string_view::npos && event == Event::Tab) {
          palette_query_ = command->name;
          if (command->accepts_argument()) palette_query_ += ' ';
          palette_cursor_ = static_cast<int>(palette_query_.size());
          palette_selected_ = 0;
        } else if (event == Event::Return) {
          if (command->argument != LocalCommandArgument::Name) close_palette();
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

std::string Tui::context_label() const {
  const auto& usage = active_session().context_usage();
  const auto rate = usage ? usage->percent() : std::nullopt;
  if (!rate) return {};
  return std::format("Ctx {:.0f}%", *rate);
}

}  // namespace mitten::tui
