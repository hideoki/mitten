#include <algorithm>
#include <array>
#include <cstdlib>
#include <format>
#include <iterator>
#include <ranges>
#include <utility>

#include "event_trace.hpp"
#include "session_time.hpp"
#include "tui_app.hpp"
#include "tui_glyphs.hpp"
#include "tui_view.hpp"

namespace mitten::tui {
namespace {

constexpr std::string_view SNIPPET_FIELD_PREFIX = "snippet:";

const std::string NOTICE_SEPARATOR = std::format(" {} ", glyph::ECHO_SEPARATOR);

std::string session_label(const SessionSnapshot& snapshot) {
  const auto& title = snapshot.session_metadata().title;
  if (title && !title->empty()) return *title;
  return snapshot.session_id().empty() ? "(opening session)" : "Untitled session";
}

}  // namespace

Tui::BufferView::UserPrompts Tui::BufferView::user_prompts() const {
  constexpr auto prompt = [](const auto& entry) -> const Message* {
    const auto* message = std::get_if<Message>(&entry);
    return message && message->role == Message::Role::User && !message->text.empty() ? message : nullptr;
  };
  // Search from each end so that a long transcript is not walked in full on every redraw of the switcher.
  const auto& entries = transcript.content().entries();
  const auto first = std::ranges::find_if(entries, prompt);
  if (first == entries.end()) return {};
  return {prompt(*first), prompt(*std::ranges::find_if(entries | std::views::reverse, prompt))};
}

std::string Tui::BufferView::switcher_title() const {
  if (const auto& title = snapshot->session_metadata().title; title && !title->empty()) return *title;
  if (snapshot->awaiting_first_prompt()) return "(new session)";
  if (const auto* first = user_prompts().first) return fit_head(display_text(first->text, false), 120);
  return session_label(*snapshot);
}

bool Tui::BufferView::waiting() const {
  return snapshot->permission() || snapshot->form() || snapshot->url_elicitation() ||
         snapshot->state() == State::AuthenticationRequired;
}

bool Tui::BufferView::unfinished_work() const {
  const auto state = snapshot->state();
  return state == State::Running || state == State::Cancelling || snapshot->permission() || snapshot->form() ||
         snapshot->url_elicitation();
}

bool Tui::BufferView::unseen_completion() const {
  return snapshot->state() == State::Ready && snapshot->completed_turns() > seen_turns;
}

Tui::BackgroundNotice Tui::background_notice(int width) const {
  int waiting = 0;
  int completed = 0;
  for (const auto& [handle, view] : views_) {
    if (!handle || handle == active_handle_ || !view.snapshot) continue;
    if (view.waiting()) {
      ++waiting;
    } else if (view.unseen_completion()) {
      ++completed;
    }
  }
  auto waiting_text = waiting ? std::format("{} {} waiting", glyph::NOTICE_WAITING, waiting) : std::string{};
  auto completed_text = completed ? std::format("{} {} completed", glyph::NOTICE_UNSEEN, completed) : std::string{};
  const std::array candidates{
      BackgroundNotice{waiting_text, completed_text},
      BackgroundNotice{waiting_text, {}},
      BackgroundNotice{{}, completed_text},
  };
  const auto fits = [width](const BackgroundNotice& notice) {
    return !(notice.waiting.empty() && notice.completed.empty()) && notice.width() <= width;
  };
  const auto chosen = std::ranges::find_if(candidates, fits);
  return chosen == candidates.end() ? BackgroundNotice{} : *chosen;
}

int Tui::BackgroundNotice::width() const {
  const int separator = waiting.empty() || completed.empty() ? 0 : ftxui::string_width(NOTICE_SEPARATOR);
  return ftxui::string_width(waiting) + separator + ftxui::string_width(completed);
}

void Tui::select_buffer(SessionHandle handle) {
  if (active_handle_ == handle) return;
  // Leaving a session during setup keeps it open where it is, even if setup fails later.
  active_view().creation_origin.reset();
  auto& next = views_.at(handle);
  active_view().draft = std::exchange(draft_, std::move(next.draft));
  active_view().cursor = std::exchange(cursor_, next.cursor);
  active_handle_ = handle;
  rendered_permission_.reset();
  rendered_question_.reset();
  manager_.event_trace().record(EventTrace::Kind::BufferSelected, handle, active_session().target().generation);
  active_view().visited = ++visit_sequence_;
  active_view().seen_turns = active_session().completed_turns();
  ++navigation_sequence_;
  close_palette();
  clear_pending_key();
  information_view_.reset();
  if (!buffer_picker_) dismiss_catalog();
  close_confirmation_.reset();
  restart_confirmation_.reset();
  update_config_browser();
  git_branch_status_.set_directory(active_session().cwd(), active_handle_);
}

const acp::Elicitation* Tui::InteractionView::question() const {
  if (!snapshot) return nullptr;
  if (catalog) {
    if (const auto* question = snapshot->catalog_elicitation()) return question;
    if (!snapshot->catalog_only()) return nullptr;
  }
  return snapshot->elicitation();
}

const acp::UrlElicitation* Tui::InteractionView::url() const {
  const auto* pending = question();
  return pending ? pending->url() : nullptr;
}

std::optional<std::uint64_t> Tui::InteractionView::question_sequence() const {
  const auto* pending = question();
  return pending ? std::optional{pending->sequence} : std::nullopt;
}

void Tui::InteractionView::apply_snapshot(std::shared_ptr<const SessionSnapshot> next) {
  const bool generation_changed = !snapshot || snapshot->target() != next->target();
  const auto previous = question_sequence();
  snapshot = std::move(next);
  if (auth_review && (generation_changed || !snapshot->can_authenticate())) auth_review.reset();
  if (generation_changed || previous != question_sequence()) {
    url_review = {};
    const auto* pending = question();
    if (const auto* form = pending ? pending->form() : nullptr) {
      form_editor.emplace(*form, true);
    } else {
      form_editor.reset();
    }
  }
}

void Tui::apply_publication(BufferView& view, SessionManager::Publication& publication) {
  const auto& next = publication.snapshot;
  if (view.snapshot && view.snapshot->revision() == next->revision() && publication.events.empty() &&
      !publication.reset_transcript)
    return;
  auto& trace = manager_.event_trace();
  if (trace.enabled() &&
      (publication.reset_transcript || next->changed_interaction_or_state(view.snapshot.get()))) {
    trace.record(EventTrace::Kind::SnapshotApplied, next->target().handle, next->target().generation, next->revision());
  }
  const bool generation_changed = !view.snapshot || view.snapshot->target() != next->target();
  if (&view == &active_view()) {
    view.seen_turns = next->completed_turns();
    if ((generation_changed || view.snapshot->can_cancel() != next->can_cancel()) &&
        pending_key_ == TURN_CANCEL_PREFIX) {
      clear_pending_key();
    }
  }
  const auto previous_state = view.snapshot ? view.snapshot->state() : State::Closed;
  view.apply_snapshot(next);
  const bool reviewing = view.workspace_editor && view.workspace_editor->mode == WorkspaceEditor::Mode::Pending;
  if (next->needs_root_review() && (!reviewing || generation_changed)) {
    view.workspace_editor.emplace(config_directory_, WorkspaceEditor::Mode::Pending, std::string(next->cwd()),
                                  std::span<const std::string>{});
  } else if (!next->needs_root_review() && reviewing) {
    view.workspace_editor.reset();
  }
  if (buffer_picker_ && previous_state == State::ClosingSession && next->state() == State::Ready) {
    for (const auto& event : publication.events)
      if (const auto* message = std::get_if<Message>(&event); message && message->role == Message::Role::System)
        binding_notice_ = message->text;
  }
  if (publication.reset_transcript) {
    view.transcript = Transcript{view.transcript.detail_level()};
    view.tool_browser.reset();
    view.link_browser.reset();
  }
  for (auto& event : publication.events) view.transcript.add(std::move(event));
  if (generation_changed || next->permission_sequence() != view.permission_sequence) {
    view.permission_sequence = next->permission_sequence();
    view.permission_choice.reset();
    view.permission_top = 0;
    view.reveal_choice = false;
    view.permission_details = false;
  }
}

void Tui::update() {
  poll_prompt_archive();
  update_link_openers();
  poll_clipboard();
  poll_event_trace_export();
  if (palette_open_ && palette_mode_ == PaletteMode::FileMention) {
    if (auto matches = workspace_file_search_.take_matches()) {
      mention_matches_ = std::move(matches->matches);
      mention_index_limited_ = matches->limited;
      mention_search_pending_ = false;
    }
  }
  if (showing_buffer_picker()) {
    const auto choices = buffer_choices();
    if (!choices.empty()) select_buffer_choice(choices[selected_buffer_choice(choices)]);
  }
  const auto previous = active_view().snapshot;
  auto publications = manager_.read_all();
  for (auto& [handle, publication] : publications) {
    if (!publication.snapshot->catalog_only()) {
      auto& view = views_.try_emplace(handle, settings_.transcript_detail_level).first->second;
      apply_publication(view, publication);
    }
  }
  if (active_handle_ && !publications.contains(active_handle_)) {
    SessionHandle recent = 0;
    for (const auto& [handle, publication] : publications) {
      if (publication.snapshot->catalog_only()) continue;
      if (!recent || views_.at(handle).visited > views_.at(recent).visited) recent = handle;
    }
    select_buffer(recent);
    if (!recent && !buffer_picker_) show_buffers(false);
  }
  if (buffer_picker_ && buffer_picker_->selected_handle && !publications.contains(buffer_picker_->selected_handle)) {
    auto next = views_.upper_bound(buffer_picker_->selected_handle);
    while (next != views_.end() && !publications.contains(next->first)) ++next;
    SessionHandle fallback = 0;
    for (const auto& [handle, publication] : publications)
      if (!publication.snapshot->catalog_only()) fallback = std::max(handle, fallback);
    buffer_picker_->selected_handle = next == views_.end() ? fallback : next->first;
  }
  std::erase_if(views_, [&](const auto& entry) { return entry.first && !publications.contains(entry.first); });

  if (navigation_) {
    const auto found = publications.find(navigation_->target);
    if (found == publications.end() || navigation_->sequence != navigation_sequence_) {
      navigation_.reset();
    } else {
      const auto& snapshot = found->second.snapshot;
      if (snapshot->state() == State::Failed) {
        const auto& entries = views_.at(navigation_->target).transcript.content().entries();
        navigation_.reset();
        if (!entries.empty()) {
          const auto diagnostics = entries | std::views::reverse;
          const auto latest = std::ranges::find_if(diagnostics, [](const auto& entry) {
            const auto* message = std::get_if<Message>(&entry);
            return message && message->role == Message::Role::System;
          });
          std::string error = "Could not open the session.";
          if (latest != diagnostics.end()) error += "\n" + std::get<Message>(*latest).text;
          say(std::move(error));
        }
      } else if (snapshot->needs_root_review() ||
                 (!snapshot->session_id().empty() && snapshot->state() != State::LoadingSession &&
                  snapshot->state() != State::Starting && snapshot->state() != State::ReviewingRoots)) {
        const auto target = navigation_->target;
        navigation_.reset();
        select_buffer(target);
      }
    }
  }

  const auto created = [](const SessionSnapshot& session) {
    return !session.session_id().empty() && session.state() != State::CreatingSession;
  };
  // The startup root override applies to every new session until one is created, so a failed setup can be retried
  // with it. Sessions created while another is pending use it too.
  if (startup_roots_ && std::ranges::any_of(views_, [&](const auto& entry) {
        return entry.second.startup_roots && created(*entry.second.snapshot);
      })) {
    startup_roots_.reset();
  }
  if (const auto origin = active_view().creation_origin) {
    if (active_session().state() == State::Failed) {
      std::string error = "Could not open the session.";
      for (const auto& entry : active_view().transcript.content().entries()) {
        if (const auto* message = std::get_if<Message>(&entry); message && message->role == Message::Role::System)
          error += "\n" + message->text;
      }
      select_buffer(views_.contains(*origin) ? *origin : 0);
      say(std::move(error));
    } else if (created(active_session())) {
      active_view().creation_origin.reset();
    }
  }
  if (previous->target().handle == active_handle_ && previous->revision() != active_view().snapshot->revision()) update_config_browser();
  git_branch_status_.set_directory(active_session().cwd(), active_handle_);

  if (session_browser_) {
    if (const auto catalog = publications.find(session_browser_->target.handle); catalog != publications.end()) {
      update_session_browser(catalog->second);
    } else {
      session_browser_.reset();
      if (buffer_picker_) {
        buffer_picker_->catalog_interaction = false;
        if (!buffer_picker_->selected_handle) {
          buffer_picker_->selected_handle = active_handle_;
          buffer_picker_->selected_saved.reset();
        }
        if (!navigation_) start_catalog();
      } else {
        catalog_filter_.reset();
      }
    }
  }
  // A catalog page installed above may predate a confirmed title.
  for (const auto& change : manager_.take_title_changes()) apply_title_change(change);
  if (buffer_picker_ && buffer_picker_->catalog_interaction && !catalog_needs_attention()) {
    const auto* catalog = session_browser_ ? session_browser_->snapshot() : nullptr;
    if (!catalog || !(session_browser_->waiting || catalog->state() == State::Authenticating ||
                      catalog->state() == State::Starting)) {
      buffer_picker_->catalog_interaction = false;
    }
  }
  if (!active_handle_ && !buffer_picker_ && !navigation_ && !active_view().workspace_editor &&
      !active_view().directory_editor && !information_view_ && !palette_open_)
    show_buffers(false);
  submit_startup_prompt();
  run_scheduled_prompts(publications);
}

std::expected<void, std::string> Tui::request_open(std::string_view path, std::optional<acp::SessionInfo> saved,
                                                   SessionOpenOptions options) {
  auto directory = resolve_directory(active_session().cwd(), path);
  if (!directory) return std::unexpected(std::move(directory.error()));
  if (saved) saved->cwd = *directory;
  const bool creating = !saved;
  if (creating && !options.roots && startup_roots_) options.roots = startup_roots_;
  auto opened = manager_.open(active_session().target(), std::move(*directory), std::move(saved), std::move(options));
  if (!opened) return std::unexpected(std::move(opened.error()));
  if (!creating) {
    navigation_ = Navigation{*opened, ++navigation_sequence_};
    return {};
  }
  // A new session is shown while it starts, so input goes to it rather than to the switcher or the previous session.
  const auto origin = active_handle_;
  buffer_picker_.reset();
  dismiss_catalog();
  auto& view = views_.try_emplace(*opened, settings_.transcript_detail_level).first->second;
  view.snapshot = manager_.snapshot(*opened);
  select_buffer(*opened);
  view.creation_origin = origin;
  view.startup_roots = startup_roots_.has_value();
  return {};
}

void Tui::open_buffer(std::string_view path, std::optional<acp::SessionInfo> saved) {
  if (auto result = request_open(path, std::move(saved)); !result) say(std::move(result.error()));
}

Tui::DirectoryEditor::DirectoryEditor(acp::SessionInfo entry, bool edit)
    : saved(std::move(entry)),
      edit_options(edit),
      form{"Enter the directory for saved session " + saved.session_id,
           {FormField{"path", "Directory", {}, FormField::Type::Text, true, {}}}},
      editor(form) {}

void Tui::open_saved(acp::SessionInfo session, bool all, bool edit_options, const AgentIdentity* identity) {
  if (identity && *identity != (active_handle_ ? active_session().identity() : command_.identity())) {
    say("The session agent changed. Open the switcher again.");
    return;
  }
  if (!edit_options && !session.additional_directories) session.additional_directories.emplace();
  if (session.cwd.empty() && all) {
    std::optional<SessionHandle> attached;
    for (const auto& [handle, buffer] : views_) {
      if (!handle ||
          !buffer.snapshot->attached_session().matches(identity ? *identity : active_session().identity(), session)) {
        continue;
      }
      if (attached) {
        attached.reset();
        break;
      }
      attached = handle;
    }
    if (attached) {
      select_buffer(*attached);
    } else {
      active_view().directory_editor.emplace(std::move(session), edit_options);
    }
    return;
  }
  if (session.cwd.empty()) session.cwd = active_session().cwd();
  if (edit_options) {
    edit_saved_workspace(std::move(session));
  } else {
    const auto directory = session.cwd;
    open_buffer(directory, std::move(session));
  }
}

void Tui::finish_directory(FormEditor& editor, FormAction action) {
  if (action == FormAction::Accept) {
    const auto path = editor.values().find("path");
    if (path == editor.values().end() || std::get<std::string>(path->second).empty()) {
      editor.set_error("Enter a directory.");
      return;
    }
    if (active_view().directory_editor->edit_options) {
      auto directory = resolve_directory(active_session().cwd(), std::get<std::string>(path->second));
      if (!directory) {
        editor.set_error(std::move(directory.error()));
        return;
      }
      auto saved = std::move(active_view().directory_editor->saved);
      saved.cwd = std::move(*directory);
      active_view().directory_editor.reset();
      edit_saved_workspace(std::move(saved));
      return;
    }
    auto opened = request_open(std::get<std::string>(path->second), active_view().directory_editor->saved);
    if (!opened) {
      editor.set_error(std::move(opened.error()));
      return;
    }
  }
  active_view().directory_editor.reset();
}

void Tui::close_buffer(SessionHandle handle, bool discard) {
  if (!handle) return;
  const auto found = views_.find(handle);
  if (found == views_.end()) return;
  const auto& buffer = found->second;
  if (buffer.unfinished_work() || (buffer_picker_ && buffer.waiting())) {
    binding_notice_ = "Wait until this session is idle to close it.";
    return;
  }
  const auto& draft = handle == active_handle_ ? draft_ : buffer.draft;
  if (!discard && (!draft.empty() || !buffer.attachments.empty())) {
    close_confirmation_ = buffer.snapshot->target();
    return;
  }
  if (auto result = manager_.close(buffer.snapshot->target()); !result) {
    binding_notice_ = std::move(result.error());
    return;
  }
  // A closed startup buffer discards its pending initial prompt with the draft.
  if (startup_submission_ && startup_submission_->handle == handle) startup_submission_.reset();
}

Tui::WorkspaceEditor::WorkspaceEditor(const TuiEnvironment::Directory& config_directory, Mode mode, std::string cwd,
                                      std::span<const std::string> roots, std::optional<acp::SessionInfo> saved,
                                      std::string base)
    : mode(mode),
      cwd(std::move(cwd)),
      base(std::move(base)),
      saved(std::move(saved)),
      form{mode == Mode::New ? "Additional directories are relative to the working directory." : this->cwd, {}},
      editor(form) {
  // The system prompt selection replaces the snippet's fields, and answering the last directory adds another.
  editor.set_hooks({
      .store =
          [this](const FormField& field, FormValue value) {
            if (field.name == PRIMARY_DIRECTORY_FIELD) return select_primary_directory(std::get<std::string>(value));
            if (field.name == SYSTEM_PROMPT_FIELD) return select_system_prompt(std::get<std::string>(value));
            // Only the last field is a directory, so only its value is known to be text.
            const bool add = &field == &form.fields.back() && !std::get<std::string>(value).empty();
            editor.values().insert_or_assign(field.name, std::move(value));
            if (add) add_directory_field();
            return true;
          },
      .clear =
          [this](const FormField& field) {
            if (field.name == SYSTEM_PROMPT_FIELD) {
              select_system_prompt("preset");
            } else {
              editor.values().erase(field.name);
            }
          },
  });
  if (mode == Mode::New) {
    const auto* home = std::getenv("HOME");
    form.fields.push_back(
        {std::string(PRIMARY_DIRECTORY_FIELD), "Working directory", {}, FormField::Type::Text, true, {}});
    editor.values().emplace(PRIMARY_DIRECTORY_FIELD, abbreviate_home(this->cwd, home ? home : ""));
  }
  if (mode != Mode::Pending) {
    auto files =
        config_directory.and_then([](const auto& directory) { return list_prompt_snippets(directory / "prompts"); });
    if (files)
      snippets = std::move(*files);
    else
      editor.set_error(std::move(files.error()));
    std::vector<acp::FormChoice> choices{{"preset", "Use preset default"}, {"omit", "Send no system prompt"}};
    for (const auto& [name, path] : snippets) choices.push_back({std::string(SNIPPET_FIELD_PREFIX) + name, name});
    form.fields.push_back(
        {std::string(SYSTEM_PROMPT_FIELD), "System prompt", {}, FormField::Type::Select, false, std::move(choices)});
    editor.values().emplace(SYSTEM_PROMPT_FIELD, std::string("preset"));
  }
  for (const auto& path : roots) {
    add_directory_field();
    editor.values().emplace(form.fields.back().name, path);
  }
  add_directory_field();
}

void Tui::WorkspaceEditor::add_directory_field() {
  const auto number = std::to_string(++directories);
  form.fields.push_back(
      {std::string(DIRECTORY_FIELD_PREFIX) + number, "Directory " + number, {}, FormField::Type::Text, false, {}});
}

bool Tui::WorkspaceEditor::select_primary_directory(const std::string& path) {
  auto directory = resolve_directory(base, expand_session_path(path));
  if (!directory) {
    editor.set_error(std::move(directory.error()));
    return false;
  }
  cwd = std::move(*directory);
  editor.values().insert_or_assign(std::string(PRIMARY_DIRECTORY_FIELD), path);
  return true;
}

bool Tui::WorkspaceEditor::editing_primary_directory() const {
  const auto selected = editor.selected();
  return editor.mode() == FormEditor::Mode::Text && selected < std::ssize(form.fields) &&
         form.fields[selected].name == PRIMARY_DIRECTORY_FIELD;
}

bool Tui::WorkspaceEditor::select_system_prompt(const std::string& choice) {
  const auto current = editor.values().find(SYSTEM_PROMPT_FIELD);
  if (current != editor.values().end() && std::get<std::string>(current->second) == choice) return true;
  std::optional<PromptSnippet> next;
  if (choice.starts_with(SNIPPET_FIELD_PREFIX)) {
    const auto name = std::string_view(choice).substr(SNIPPET_FIELD_PREFIX.size());
    auto loaded = load_prompt_snippet(snippets.find(name)->second);
    if (!loaded) {
      editor.set_error(std::move(loaded.error()));
      return false;
    }
    next = std::move(*loaded);
  }
  auto begin = std::ranges::find(form.fields, SYSTEM_PROMPT_FIELD, &FormField::name) + 1;
  const auto end = begin + (snippet ? snippet->form.fields.size() : 0);
  for (auto field = begin; field != end; ++field) editor.values().erase(field->name);
  begin = form.fields.erase(begin, end);
  if (next) {
    auto fields = next->form.fields;
    for (auto& field : fields) field.name.insert(0, SNIPPET_FIELD_PREFIX);
    form.fields.insert(begin, std::make_move_iterator(fields.begin()), std::make_move_iterator(fields.end()));
  }
  snippet = std::move(next);
  editor.values().insert_or_assign(std::string(SYSTEM_PROMPT_FIELD), choice);
  return true;
}

void Tui::edit_new_workspace(std::string_view path) {
  auto cwd = resolve_directory(active_session().cwd(), path);
  if (!cwd) {
    say(std::move(cwd.error()));
    return;
  }
  active_view().workspace_editor.emplace(config_directory_, WorkspaceEditor::Mode::New, std::move(*cwd),
                                         startup_roots_.value_or(command_.session.additional_directories), std::nullopt,
                                         std::string(active_session().cwd()));
}

void Tui::edit_saved_workspace(acp::SessionInfo saved) {
  const auto roots = saved.additional_directories.value_or(std::vector<std::string>{});
  const auto cwd = saved.cwd;
  active_view().workspace_editor.emplace(config_directory_, WorkspaceEditor::Mode::Saved, cwd, roots, std::move(saved));
}

void Tui::finish_workspace(FormEditor& editor, FormAction action) {
  auto& invoking = active_view();
  auto& workspace = *invoking.workspace_editor;
  std::expected<void, std::string> result;
  if (action == FormAction::Accept) {
    if (workspace.mode == WorkspaceEditor::Mode::New &&
        !editor.values().contains(std::string(WorkspaceEditor::PRIMARY_DIRECTORY_FIELD))) {
      editor.set_error("Enter a working directory.");
      return;
    }
    std::vector<std::string> paths;
    for (const auto& field : workspace.form.fields) {
      if (!field.name.starts_with(WorkspaceEditor::DIRECTORY_FIELD_PREFIX) ||
          field.name == WorkspaceEditor::PRIMARY_DIRECTORY_FIELD)
        continue;
      const auto found = editor.values().find(field.name);
      if (found == editor.values().end()) continue;
      const auto& path = std::get<std::string>(found->second);
      if (!path.empty()) paths.push_back(path);
    }
    auto roots = resolve_workspace_roots(workspace.cwd, paths);
    if (!roots) {
      editor.set_error(std::move(roots.error()));
      return;
    }
    SessionOpenOptions options{.roots = std::move(*roots)};
    if (workspace.snippet) {
      acp::FormValues values;
      for (const auto& field : workspace.snippet->form.fields) {
        const auto found = editor.values().find(std::string(SNIPPET_FIELD_PREFIX) + field.name);
        if (found != editor.values().end()) values.emplace(field.name, found->second);
      }
      if (const auto valid = acp::validate_form(workspace.snippet->form, values); !valid) {
        editor.set_error(valid.error());
        return;
      }
      options.system_prompt = FilledPromptSnippet{*workspace.snippet, std::move(values)};
    } else if (const auto selected = editor.values().find(WorkspaceEditor::SYSTEM_PROMPT_FIELD);
               selected != editor.values().end() && std::get<std::string>(selected->second) == "omit") {
      options.system_prompt = OmitSystemPrompt{};
    }
    switch (workspace.mode) {
      case WorkspaceEditor::Mode::Pending:
        result = manager_.complete_root_review(active_session().target(), std::move(options.roots));
        break;
      case WorkspaceEditor::Mode::Disconnected:
        result = manager_.reopen(active_session().target(), terminal_auth_available(command_), std::move(options));
        break;
      case WorkspaceEditor::Mode::New:
      case WorkspaceEditor::Mode::Saved:
        result = request_open(workspace.cwd, workspace.saved, std::move(options));
        break;
    }
  } else if (workspace.mode == WorkspaceEditor::Mode::Pending) {
    result = manager_.complete_root_review(active_session().target(), std::nullopt);
  }
  if (!result) {
    editor.set_error(std::move(result.error()));
    return;
  }
  const bool restore_switcher = workspace.from_switcher && action != FormAction::Accept;
  invoking.workspace_editor.reset();
  if (restore_switcher) show_buffers(false);
}

void Tui::reopen_buffer(bool edit_options) {
  if (edit_options && active_session().state() == State::Failed && active_session().has_saved_session()) {
    active_view().workspace_editor.emplace(config_directory_, WorkspaceEditor::Mode::Disconnected,
                                           std::string(active_session().cwd()),
                                           active_session().additional_directories());
    return;
  }
  if (auto result = manager_.reopen(active_session().target(), terminal_auth_available(command_)); !result) {
    say(std::move(result.error()));
  }
}

Tui::InteractionView* Tui::interaction_view() {
  if (buffer_picker_ && !buffer_picker_->catalog_interaction) return nullptr;
  if (!session_browser_) return &active_view();
  auto& browser = *session_browser_;
  return browser.snapshot() ? &browser.interaction : nullptr;
}

void Tui::show_buffers(bool edit_options) {
  ++navigation_sequence_;
  dismiss_catalog();
  close_palette();
  buffer_picker_.emplace(BufferPicker{
      .selected_handle = active_handle_, .selected_create = !active_handle_, .edit_options = edit_options});
  start_catalog();
}

std::vector<Tui::BufferChoice> Tui::buffer_choices() const {
  const auto& filter = *catalog_filter_;
  std::vector<BufferChoice> choices;
  if (!filter.search) choices.push_back({.create = true});
  for (const auto& [handle, view] : views_) {
    if (!handle) continue;
    const auto& session = *view.snapshot;
    if (!filter.filtering() || filter.matches(session.session_id(), session.cwd(), view.switcher_title())) {
      choices.push_back({.handle = handle});
    }
  }
  if (!session_browser_) return choices;
  for (const auto& [entry, in_current_directory, directory] : session_browser_->entries) {
    if ((!filter.all && !in_current_directory) ||
        !filter.matches(entry.session_id, entry.cwd, entry.title ? std::string_view(*entry.title) : std::string_view{})) {
      continue;
    }
    const auto already_open = [&](const auto& item) {
      const auto& session = *item.second.snapshot;
      const auto* catalog = session_browser_->snapshot();
      return item.first && catalog &&
             session.attached_session().matches(
                 catalog->identity(), entry,
                 catalog->shared_connection() && session.target().generation == catalog->target().generation);
    };
    const auto matches = std::ranges::count_if(views_, already_open);
    if (matches == 0 || (entry.cwd.empty() && matches > 1))
      choices.push_back({.saved = &entry, .directory = directory});
  }
  if (catalog_needs_attention()) choices.emplace_back();
  return choices;
}

int Tui::selected_buffer_choice(std::span<const BufferChoice> choices) const {
  const auto& picker = *buffer_picker_;
  auto selected = std::ranges::find_if(choices, [&](const auto& choice) {
    if (choice.create || picker.selected_create) return choice.create && picker.selected_create;
    if (picker.selected_saved) return choice.saved && same_catalog_entry(*choice.saved, *picker.selected_saved);
    return !choice.saved && choice.handle == picker.selected_handle;
  });
  if (selected == choices.end() && active_handle_) {
    selected = std::ranges::find(choices, active_handle_, &BufferChoice::handle);
  }
  return selected == choices.end() ? 0 : static_cast<int>(selected - choices.begin());
}

void Tui::select_buffer_choice(const BufferChoice& choice) {
  buffer_picker_->selected_create = choice.create;
  buffer_picker_->selected_handle = choice.handle;
  buffer_picker_->selected_saved = choice.saved ? std::optional{*choice.saved} : std::nullopt;
}

bool Tui::can_create_from_switcher() const {
  const auto* catalog = session_browser_ ? session_browser_->snapshot() : nullptr;
  return !navigation_ && (active_handle_ || (catalog && catalog->state() == State::Closed));
}

bool Tui::can_delete_choice(const BufferChoice& choice) const {
  return choice.saved && !choice.saved->session_id.empty() && session_browser_->can_delete();
}

SessionHandle Tui::highlighted_buffer() const {
  if (!buffer_picker_) return active_handle_;
  if (!showing_buffer_picker() || close_confirmation_ || title_editor_ ||
      (session_browser_ && session_browser_->confirm_delete))
    return 0;
  const auto choices = buffer_choices();
  return choices.empty() ? 0 : choices[selected_buffer_choice(choices)].handle;
}

bool Tui::handle_buffers(const ftxui::Event& key) {
  using ftxui::Event;
  const auto& event = key == Event::Special("\x1bp") ? Event::PageUp : key == Event::AltV ? Event::PageDown : key;
  if (title_editor_) {
    handle_title_editor(key);
    return true;
  }
  if (restart_confirmation_) {
    auto& review = *restart_confirmation_;
    const auto page = std::max(1, pane_height_ - 1);
    if (event == Event::PageUp) review.top = std::max(0, review.top - page);
    if (event == Event::PageDown) review.top = std::min(review.bottom, review.top + page);
    if (event == Event::Character('y')) {
      const auto approved = *std::exchange(restart_confirmation_, {});
      perform_restart(approved.target, approved.mode, true);
    } else if (event == Event::Character('n') || event == Event::Escape || event == Event::CtrlC) {
      restart_confirmation_.reset();
    }
    return true;
  }
  if (close_confirmation_) {
    if (event == Event::Character('y')) {
      const auto target = *std::exchange(close_confirmation_, {});
      const auto found = views_.find(target.handle);
      if (found != views_.end() && found->second.snapshot->target() == target)
        close_buffer(target.handle, true);
      else
        binding_notice_ = "The session changed before close was confirmed.";
    } else if (event == Event::Character('n') || event == Event::Escape || event == Event::CtrlC) {
      close_confirmation_.reset();
    }
    return true;
  }
  if (!showing_buffer_picker()) return false;
  auto& filter = *catalog_filter_;
  if (session_browser_ && session_browser_->confirm_delete) {
    handle_sessions(event);
    return true;
  }
  if (event == Event::Escape || event == Event::CtrlC) {
    if (event == Event::Escape && filter.search) {
      filter.search.reset();
    } else if (active_handle_) {
      buffer_picker_.reset();
      dismiss_catalog();
    }
    return true;
  }
  if (session_browser_ && session_browser_->deleting) return true;
  if (handle_catalog_filter(event)) return true;
  const auto choices = buffer_choices();
  if (choices.empty()) return true;
  const auto selected = selected_buffer_choice(choices);
  const auto page_size = std::max(1, (pane_height_ - 2 - filter.search.has_value()) / 2);
  const auto index = move_selection(event, selected, static_cast<int>(choices.size()), page_size);
  const auto choice = !filter.search && event == Event::Character('n') ? choices.front() : choices[index];
  if (index != selected) select_buffer_choice(choice);
  if (!filter.search && event == Event::CtrlD) {
    if (choice.handle) close_buffer(choice.handle);
    return true;
  }
  if (!filter.search && event == Event::Character('D') && can_delete_choice(choice)) {
    session_browser_->confirm_delete.emplace(*choice.saved);
    return true;
  }
  if (!filter.search && event == Event::Character('r')) {
    edit_choice_title(choice);
    return true;
  }
  const bool edit_requested = is_shift_enter(event) || (!filter.search && event == Event::Character('e'));
  const bool edit_options = edit_requested || buffer_picker_->edit_options;
  if (event != Event::Return && !(choice.create && event == Event::Character('n')) && !edit_requested) return true;
  if (choice.create) {
    if (!can_create_from_switcher()) return true;
    if (edit_options) {
      buffer_picker_.reset();
      dismiss_catalog();
      edit_new_workspace({});
      if (active_view().workspace_editor) active_view().workspace_editor->from_switcher = true;
    } else {
      open_buffer({});
    }
  } else if (choice.handle) {
    buffer_picker_.reset();
    dismiss_catalog();
    select_buffer(choice.handle);
    if (edit_options && active_session().state() == State::Failed && active_session().has_saved_session()) {
      reopen_buffer(true);
    }
  } else if (choice.saved) {
    if (!session_browser_->snapshot()->can_reopen_sessions()) {
      binding_notice_ = "This agent does not support reopening sessions.";
      return true;
    }
    const bool all = filter.all;
    const auto identity = session_browser_->snapshot()->identity();
    auto entry = *choice.saved;
    buffer_picker_.reset();
    dismiss_catalog();
    open_saved(std::move(entry), all, edit_options, &identity);
  } else if (event == Event::Return) {
    buffer_picker_->catalog_interaction = true;
  }
  return true;
}

void Tui::append_quit_confirmation_rows(std::vector<Row>& rows, int width) const {
  std::vector<Row> sessions;
  for (const auto& [handle, view] : views_) {
    if (!handle || !view.snapshot || !view.unfinished_work()) continue;
    const auto status = view.waiting() ? std::string("Action required") : std::string(view.snapshot->status());
    wrap(sessions, display_text(session_label(*view.snapshot), false) + "  " + display_text(status, false), width,
         StyleRole::Plain, "  ");
  }
  if (sessions.empty()) {
    wrap(rows, "Quit Mitten?", width, StyleRole::Warning, {}, true);
    wrap(rows, "No session has unfinished work now.", width, StyleRole::Secondary);
  } else {
    const auto count = std::ranges::count_if(views_, [](const auto& entry) {
      return entry.first && entry.second.snapshot && entry.second.unfinished_work();
    });
    wrap(rows,
         std::format("Quit Mitten and interrupt unfinished work in {} {}?", count, count == 1 ? "session" : "sessions"),
         width, StyleRole::Warning, {}, true);
    rows.push_back({});
    std::ranges::move(sessions, std::back_inserter(rows));
  }
}

ftxui::Element Tui::render_buffers(int width, int terminal_height) {
  using namespace ftxui;
  if (title_editor_) return render_title_editor(width);
  if (restart_confirmation_) {
    auto& review = *restart_confirmation_;
    std::vector<Row> rows;
    wrap(rows,
         review.mode == SessionManager::RestartMode::NewSession ? "Force restart the agent and start a new session?"
                                                                : "Force restart the agent and reopen this session?",
         width, StyleRole::Warning, {}, true);
    for (const auto& [handle, view] : views_) {
      const auto& snapshot = *view.snapshot;
      if (!handle || snapshot.target().generation != review.target.generation) continue;
      wrap(rows, session_label(snapshot) + "  " + std::string(snapshot.cwd()), width, StyleRole::Plain, "  ");
    }
    wrap(rows, "Unsent drafts and attachments stay in their buffers.", width, StyleRole::Secondary);
    review.bottom = last_page(rows.size(), pane_height_);
    review.top = std::clamp(review.top, 0, review.bottom);
    return render_rows(rows, review.top, pane_height_);
  }
  if (close_confirmation_) {
    std::vector<Row> rows;
    wrap(rows, "Discard unsent draft and attachments and close this session?", width, StyleRole::Warning, {}, true);
    return render_rows(rows, 0, pane_height_);
  }
  if (session_browser_ && session_browser_->confirm_delete) return render_sessions(width, terminal_height);
  int height = pane_height_;
  auto layout = render_catalog_filter("Switch session", width, height);
  if (height <= 0) return vbox(std::move(layout));
  const auto& filter = *catalog_filter_;
  const auto choices = buffer_choices();
  const int selected_choice = selected_buffer_choice(choices);
  const int detail_width = width >= 104 ? std::min(48, width / 3) : 0;
  const int list_width = width - (detail_width ? detail_width + 1 : 0);
  constexpr int MARKER_WIDTH = 2;
  constexpr int STATUS_WIDTH = 20;
  constexpr int AGE_WIDTH = 7;
  const int title_width = list_width - MARKER_WIDTH - STATUS_WIDTH - AGE_WIDTH;
  const auto column = [](std::string value, int width) {
    constexpr int COLUMN_GAP = 2;
    value = fit_head(display_text(value, false), width - COLUMN_GAP);
    value.append(std::max(0, width - string_width(value)), ' ');
    return value;
  };
  const auto now = std::time(nullptr);
  const auto age = [now](const auto& timestamp) { return relative_age(timestamp, now); };
  std::vector<Row> rows{
      {"  " + column("Session", title_width) + column("Status", STATUS_WIDTH) + "Updated", StyleRole::Secondary},
      {"Open sessions", StyleRole::Heading}};
  std::vector<RowSuffix> spinners;
  const bool create_row = !choices.empty() && choices.front().create;
  if (create_row) rows.insert(rows.begin(), Row{"New session"});
  int selected = create_row && selected_choice == 0 ? 0 : -1;
  int index = create_row ? 1 : 0;
  for (; index < static_cast<int>(choices.size()) && choices[index].handle; ++index) {
    const auto& view = views_.at(choices[index].handle);
    const auto& snapshot = *view.snapshot;
    const auto name = view.switcher_title();
    const bool waiting = view.waiting();
    const bool unseen = view.unseen_completion();
    const bool running = snapshot.state() == State::Running || snapshot.state() == State::Cancelling;
    const bool failed = snapshot.state() == State::Failed || snapshot.agent_stopped() || snapshot.cancel_timed_out() ||
                        snapshot.status().ends_with(" failed");
    const bool animate = running && !waiting && !failed;
    const auto role = failed              ? StyleRole::Error
                      : waiting || unseen ? StyleRole::Warning
                      : running           ? StyleRole::RunningBuffer
                                          : StyleRole::Secondary;
    std::string marker(failed    ? glyph::ACTIVITY_FAILED
                       : waiting ? glyph::NOTICE_WAITING
                       : unseen  ? glyph::NOTICE_UNSEEN
                                 : glyph::SESSION_IDLE);
    Row row{};
    if (animate) {
      spinners.push_back({static_cast<int>(rows.size()), render_spinner({.selected = index == selected_choice}), true});
    } else {
      row.text = marker;
      row.spans.push_back({0, marker.size(), role});
    }
    row.text += " " + column(name, title_width);
    const auto status = column(failed    ? std::string(snapshot.status())
                               : waiting ? "Action required"
                               : unseen  ? "Ready · unseen"
                                         : std::string(snapshot.status()),
                               STATUS_WIDTH);
    row.spans.push_back({row.text.size(), status.size(), role});
    row.text += status + std::format("{:>{}}", age(snapshot.session_metadata().updated_at), AGE_WIDTH);
    if (index == selected_choice) selected = static_cast<int>(rows.size());
    rows.push_back(std::move(row));
  }
  if (index == static_cast<int>(create_row))
    rows.push_back({filter.filtering() ? "No matching open sessions" : "No open sessions", StyleRole::Secondary});
  rows.emplace_back();
  rows.push_back({"Saved sessions", StyleRole::Heading});
  std::optional<std::string_view> group;
  const auto* home = std::getenv("HOME");
  const bool has_saved_choices = index < static_cast<int>(choices.size());
  const auto& error = session_browser_ ? session_browser_->error : buffer_picker_->error;
  if (!error.empty()) wrap(rows, error, list_width, StyleRole::Warning);
  if (!has_saved_choices && error.empty()) {
    const char* status = filter.filtering() ? "No matching saved sessions" : "No saved sessions to open";
    if (session_browser_ && session_browser_->waiting) {
      status = "Loading sessions…";
    } else if (session_browser_ && session_browser_->next_cursor) {
      status = filter.filtering() ? "No matches on loaded pages" : "No saved sessions on this page";
    }
    rows.push_back({status, StyleRole::Secondary});
  }
  for (; index < static_cast<int>(choices.size()); ++index) {
    const auto choice = choices[index];
    if (choice.saved) {
      const auto& entry = *choice.saved;
      if (group != choice.directory) {
        if (group) rows.emplace_back();
        group = choice.directory;
        const auto heading = choice.directory.empty() ? "Unknown directory" : abbreviate_home(choice.directory, home ? home : "");
        rows.push_back({fit_tail(display_text(heading, false), list_width), StyleRole::Secondary});
      }
      if (index == selected_choice) selected = static_cast<int>(rows.size());
      const auto title = entry.title && !entry.title->empty() ? *entry.title : "Untitled session";
      rows.push_back(
          {"  " + column(title, title_width) + std::string(STATUS_WIDTH, ' ') + std::format("{:>{}}", age(entry.updated_at), AGE_WIDTH)});
    } else {
      if (index == selected_choice) selected = static_cast<int>(rows.size());
      const auto action =
          session_browser_->interaction.question() ? "Answer question to list sessions" : "Sign in to list sessions";
      rows.push_back({fit_head(action, list_width), StyleRole::Warning});
    }
  }
  auto list = render_menu(rows, height, selected, 1, spinners) | size(WIDTH, EQUAL, list_width);
  if (detail_width && !choices.empty()) {
    std::vector<Row> details;
    const auto field = [&](std::string_view label, std::string_view value) {
      if (value.empty()) return;
      if (!details.empty()) details.emplace_back();
      wrap(details, label, detail_width, StyleRole::Heading);
      wrap(details, display_text(value, false), detail_width);
    };
    const auto choice = choices[selected_choice];
    const auto* snap = choice.handle ? views_.at(choice.handle).snapshot.get() : nullptr;
    const auto* catalog = session_browser_ ? session_browser_->snapshot() : nullptr;
    if (choice.saved || snap) {
      const auto& timestamp = snap ? snap->session_metadata().updated_at : choice.saved->updated_at;
      field("Title",
            snap ? views_.at(choice.handle).switcher_title() : choice.saved->title.value_or("Untitled session"));
      field("Directory", snap ? snap->cwd() : choice.saved->cwd);
      if (snap || catalog) field("Agent", (snap ? snap : catalog)->agent_label());
      if (snap) {
        field("Status", snap->status());
        const auto context = snap->snippet_context();
        field("Model", context.model_name);
        field("Effort", context.thought_level);
        if (const auto& usage = snap->context_usage(); usage && usage->percent())
          field("Context", std::format("{:.0f}%", *usage->percent()));
      }
      if (auto activity = activity_time(timestamp)) {
        std::tm local{};
        char time[32];
        if (localtime_r(&activity->first, &local) && std::strftime(time, sizeof(time), "%Y-%m-%d %H:%M", &local))
          field("Updated", time);
      }
      if (snap) {
        const auto preview = [&](const Message& prompt) {
          return fit_head(display_text(prompt.text, false), detail_width * 2);
        };
        if (const auto prompts = views_.at(choice.handle).user_prompts(); prompts.first) {
          field("First prompt", preview(*prompts.first));
          field("Last prompt", preview(*prompts.last));
        }
      }
    }
    layout.push_back(hbox({std::move(list), separator(), render_rows(details, 0, height) | flex}));
  } else {
    layout.push_back(std::move(list));
  }
  return vbox(std::move(layout));
}

}  // namespace mitten::tui
