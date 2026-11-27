#include <unistd.h>

#include <algorithm>
#include <ranges>
#include <utility>

#include "tui_app.hpp"
#include "tui_view.hpp"

namespace mitten::tui {
namespace {

std::expected<std::string, std::string> resolve_directory(std::string_view base, std::string_view path) {
  if (path.contains('\0')) return std::unexpected("The directory contains an invalid character.");
  const std::filesystem::path requested = std::filesystem::path(base) / std::filesystem::path(path);
  std::error_code error;
  const auto directory = std::filesystem::canonical(requested, error);
  if (error || !std::filesystem::is_directory(directory, error) || access(directory.c_str(), R_OK | X_OK) != 0) {
    return std::unexpected("Could not access directory " + requested.string());
  }
  return directory.string();
}

}  // namespace

void Tui::select_buffer(SessionHandle handle) {
  if (active_handle_ == handle) return;
  auto& next = views_.at(handle);
  active_view().draft = std::exchange(draft_, std::move(next.draft));
  active_view().cursor = std::exchange(cursor_, next.cursor);
  active_handle_ = handle;
  active_view().visited = ++visit_sequence_;
  active_view().seen_turns = active_session().completed_turns();
  if (!handle) active_view().welcome.emplace();
  ++navigation_sequence_;
  palette_open_ = false;
  pending_key_.clear();
  help_view_.reset();
  if (!buffer_picker_) dismiss_catalog();
  close_confirmation_.reset();
  restart_confirmation_.reset();
  update_config_browser();
  git_branch_status_.set_directory(active_session().cwd(), active_handle_);
}

const acp_v1::Elicitation* Tui::InteractionView::question() const {
  if (!snapshot) return nullptr;
  if (catalog) {
    if (const auto* question = snapshot->catalog_elicitation()) return question;
    if (!snapshot->catalog_only()) return nullptr;
  }
  return snapshot->elicitation();
}

const acp_v1::UrlElicitation* Tui::InteractionView::url() const {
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
  if (auth_review && !snapshot->can_authenticate()) auth_review.reset();
  if (generation_changed || previous != question_sequence()) {
    url_review = {};
    const auto* pending = question();
    if (const auto* form = pending ? pending->form() : nullptr) {
      form_editor.emplace(*form);
    } else {
      form_editor.reset();
    }
  }
}

void Tui::apply_publication(BufferView& view, SessionManager::Publication& publication) {
  const auto& next = publication.snapshot;
  if (view.snapshot && view.snapshot->revision() == next->revision()) return;
  const bool generation_changed = !view.snapshot || view.snapshot->target() != next->target();
  if (&view == &active_view()) {
    view.seen_turns = next->completed_turns();
    if ((generation_changed || view.snapshot->can_cancel() != next->can_cancel()) &&
        pending_key_ == TURN_CANCEL_PREFIX) {
      pending_key_.clear();
    }
  }
  view.apply_snapshot(next);
  if (publication.reset_transcript) {
    view.transcript = Transcript{view.transcript.detail_level()};
    view.tool_browser.reset();
    view.link_browser.reset();
  }
  for (auto& event : publication.events) view.transcript.add(std::move(event));
  if (!view.transcript.empty()) view.welcome.reset();
  if (generation_changed || next->permission_sequence() != view.permission_sequence) {
    view.permission_sequence = next->permission_sequence();
    view.permission_choice.reset();
    view.permission_top = 0;
    view.reveal_choice = false;
  }
}

void Tui::update() {
  if (palette_open_ && palette_mode_ == PaletteMode::FileMention) {
    if (auto matches = workspace_file_search_.take_matches()) {
      mention_matches_ = std::move(*matches);
      mention_search_pending_ = false;
    }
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
  }
  std::erase_if(views_, [&](const auto& entry) { return entry.first && !publications.contains(entry.first); });

  if (navigation_) {
    const auto found = publications.find(navigation_->target);
    if (found == publications.end() || navigation_->sequence != navigation_sequence_) {
      navigation_.reset();
    } else {
      const auto& snapshot = found->second.snapshot;
      if (snapshot->state() == State::Failed) {
        const auto& transcript = views_.at(navigation_->target).transcript;
        navigation_.reset();
        if (!transcript.empty()) say("Could not open the session. See its buffer for the agent's diagnostic.");
      } else if (!snapshot->session_id().empty() && snapshot->state() != State::LoadingSession &&
                 snapshot->state() != State::Starting) {
        const auto target = navigation_->target;
        navigation_.reset();
        select_buffer(target);
      }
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
        start_catalog(true);
      } else {
        catalog_filter_.reset();
      }
    }
  }
  if (buffer_picker_ && buffer_picker_->catalog_interaction && !catalog_needs_attention()) {
    const auto* catalog = session_browser_ ? session_browser_->snapshot() : nullptr;
    if (!catalog || !(session_browser_->waiting || catalog->state() == State::Authenticating ||
                      catalog->state() == State::Starting)) {
      buffer_picker_->catalog_interaction = false;
    }
  }
  const auto active = publications.find(active_handle_);
  if (active != publications.end()) {
    update_welcome(std::move(active->second.recent_sessions));
  }
}

std::expected<void, std::string> Tui::request_open(std::string_view path, std::optional<acp_v1::SessionInfo> saved) {
  auto directory = resolve_directory(active_session().cwd(), path);
  if (!directory) return std::unexpected(std::move(directory.error()));
  if (saved) saved->cwd = *directory;
  auto opened = manager_.open(active_session().target(), std::move(*directory), std::move(saved));
  if (!opened) return std::unexpected(std::move(opened.error()));
  navigation_ = Navigation{*opened, ++navigation_sequence_};
  return {};
}

void Tui::open_buffer(std::string_view path, std::optional<acp_v1::SessionInfo> saved) {
  if (auto result = request_open(path, std::move(saved)); !result) say(std::move(result.error()));
}

Tui::DirectoryEditor::DirectoryEditor(acp_v1::SessionInfo entry)
    : saved(std::move(entry)),
      form{"Enter the directory for saved session " + saved.session_id,
           {FormField{"path", "Directory", {}, FormField::Type::Text, true, {}}}},
      editor(form) {}

void Tui::open_saved(acp_v1::SessionInfo session, bool all) {
  if (session.cwd.empty() && all) {
    std::optional<SessionHandle> attached;
    for (const auto& [handle, buffer] : views_) {
      if (!handle || buffer.snapshot->session_id() != session.session_id || buffer.snapshot->state() == State::Failed) {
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
      active_view().directory_editor.emplace(std::move(session));
    }
    return;
  }
  const auto directory = session.cwd;
  open_buffer(directory, std::move(session));
}

void Tui::finish_directory(FormEditor& editor, FormAction action) {
  if (action == FormAction::Accept) {
    const auto path = editor.values.find("path");
    if (path == editor.values.end() || std::get<std::string>(path->second).empty()) {
      editor.error = "Enter a directory.";
      return;
    }
    auto opened = request_open(std::get<std::string>(path->second), active_view().directory_editor->saved);
    if (!opened) {
      editor.error = std::move(opened.error());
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
  const auto& draft = handle == active_handle_ ? draft_ : buffer.draft;
  if (!discard && (!draft.empty() || !buffer.attachments.empty())) {
    close_confirmation_ = buffer.snapshot->target();
    return;
  }
  if (auto result = manager_.close(buffer.snapshot->target()); !result) say(std::move(result.error()));
}

void Tui::reopen_buffer() {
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

void Tui::show_buffers() {
  ++navigation_sequence_;
  dismiss_catalog();
  palette_open_ = false;
  buffer_picker_.emplace(BufferPicker{.selected_handle = active_handle_});
  start_catalog(true);
}

std::vector<Tui::BufferChoice> Tui::buffer_choices() const {
  const auto& filter = *catalog_filter_;
  std::vector<BufferChoice> choices;
  for (const auto& [handle, view] : views_) {
    if (!handle) continue;
    const auto& session = *view.snapshot;
    const auto& title = session.session_metadata().title;
    if ((filter.all || filter.in_current_directory(session.cwd())) &&
        filter.matches(session.session_id(), session.cwd(), title ? std::string_view(*title) : std::string_view{})) {
      choices.push_back({.handle = handle});
    }
  }
  if (!session_browser_) return choices;
  for (const auto& [entry, in_current_directory] : session_browser_->entries) {
    if ((!filter.all && !in_current_directory) ||
        !filter.matches(entry.session_id, entry.cwd, entry.title ? std::string_view(*entry.title) : std::string_view{})) {
      continue;
    }
    const auto already_open = [&](const auto& item) {
      const auto& session = *item.second.snapshot;
      return item.first && session.state() != State::Failed && entry.session_id == session.session_id() &&
             (entry.cwd.empty() || entry.cwd == session.cwd() ||
              (in_current_directory && filter.in_current_directory(session.cwd())));
    };
    if (std::ranges::none_of(views_, already_open)) choices.push_back({.saved = &entry});
  }
  if (catalog_needs_attention()) choices.emplace_back();
  return choices;
}

int Tui::selected_buffer_choice(std::span<const BufferChoice> choices) const {
  const auto& picker = *buffer_picker_;
  auto selected = std::ranges::find_if(choices, [&](const auto& choice) {
    if (picker.selected_saved) return choice.saved && same_catalog_entry(*choice.saved, *picker.selected_saved);
    return !choice.saved && choice.handle == picker.selected_handle;
  });
  if (selected == choices.end() && active_handle_) {
    selected = std::ranges::find(choices, active_handle_, &BufferChoice::handle);
  }
  return selected == choices.end() ? 0 : static_cast<int>(selected - choices.begin());
}

SessionHandle Tui::highlighted_buffer() const {
  if (!buffer_picker_) return active_handle_;
  if (!showing_buffer_picker() || close_confirmation_) return 0;
  const auto choices = buffer_choices();
  return choices.empty() ? 0 : choices[selected_buffer_choice(choices)].handle;
}

bool Tui::handle_buffers(const ftxui::Event& event) {
  using ftxui::Event;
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
      if (auto result = manager_.close(target); !result) say(std::move(result.error()));
    } else if (event == Event::Character('n') || event == Event::Escape || event == Event::CtrlC) {
      close_confirmation_.reset();
    }
    return true;
  }
  if (!showing_buffer_picker()) return false;
  auto& filter = *catalog_filter_;
  if (event == Event::Escape || event == Event::CtrlC) {
    if (event == Event::Escape && filter.search) {
      filter.search.reset();
    } else {
      buffer_picker_.reset();
      dismiss_catalog();
    }
    return true;
  }
  if (handle_catalog_filter(event)) return true;
  const auto choices = buffer_choices();
  if (choices.empty()) return true;
  const auto selected = selected_buffer_choice(choices);
  const auto page_size = std::max(1, (pane_height_ - 2 - filter.search.has_value()) / 2);
  const auto index = move_selection(event, selected, static_cast<int>(choices.size()), page_size);
  const auto choice = choices[index];
  if (index != selected) {
    buffer_picker_->selected_handle = choice.handle;
    buffer_picker_->selected_saved = choice.saved ? std::optional{*choice.saved} : std::nullopt;
  }
  if (event != Event::Return) return true;
  if (choice.handle) {
    buffer_picker_.reset();
    dismiss_catalog();
    select_buffer(choice.handle);
  } else if (choice.saved) {
    const bool all = filter.all;
    auto entry = *choice.saved;
    buffer_picker_.reset();
    dismiss_catalog();
    open_saved(std::move(entry), all);
  } else {
    buffer_picker_->catalog_interaction = true;
  }
  return true;
}

ftxui::Element Tui::render_buffers(int width) {
  using namespace ftxui;
  if (restart_confirmation_) {
    auto& review = *restart_confirmation_;
    std::vector<Row> rows;
    wrap(rows, review.mode == SessionManager::RestartMode::NewSession
                   ? "Force restart the agent and start a new session?"
                   : "Force restart the agent and reopen this session?",
         width, ATTENTION, true);
    for (const auto& [handle, view] : views_) {
      const auto& snapshot = *view.snapshot;
      if (!handle || snapshot.target().generation != review.target.generation) continue;
      const auto& title = snapshot.session_metadata().title;
      const auto label = title && !title->empty() ? *title :
                        snapshot.session_id().empty() ? "(opening session)" : std::string(snapshot.session_id());
      wrap(rows, label + "  " + std::string(snapshot.cwd()), width, Color::Default, false, "  ");
    }
    wrap(rows, "Unsent drafts and attachments stay in their buffers.", width, MUTED);
    review.bottom = last_page(rows.size(), pane_height_);
    review.top = std::clamp(review.top, 0, review.bottom);
    return render_rows(rows, review.top, pane_height_);
  }
  if (close_confirmation_) {
    std::vector<Row> rows;
    wrap(rows, "Discard unsent draft and attachments and close this buffer?", width, ATTENTION, true);
    return render_rows(rows, 0, pane_height_);
  }
  int height = pane_height_;
  auto layout = render_catalog_filter("Switch session", width, height);
  if (height <= 0) return vbox(std::move(layout));
  const auto& filter = *catalog_filter_;
  const auto choices = buffer_choices();
  const int selected_choice = selected_buffer_choice(choices);
  std::vector<Row> rows{{"Open buffers", ACCENT, true}};
  std::vector<RowSuffix> spinners;
  int selected = -1;
  int index = 0;
  for (; index < static_cast<int>(choices.size()) && choices[index].handle; ++index) {
    const auto handle = choices[index].handle;
    const auto& view = views_.at(handle);
    if (index == selected_choice) selected = static_cast<int>(rows.size());
    const auto& snapshot = *view.snapshot;
    const auto& title = snapshot.session_metadata().title;
    const auto name = snapshot.awaiting_first_prompt() ? std::string("(new session)")
                      : title && !title->empty()       ? *title
                                                       : std::string(snapshot.session_id());
    const bool question = snapshot.permission() || snapshot.form() || snapshot.url_elicitation() ||
                          snapshot.state() == State::AuthenticationRequired;
    const bool unseen = snapshot.state() == State::Ready && snapshot.completed_turns() > view.seen_turns;
    const bool running = snapshot.state() == State::Running || snapshot.state() == State::Cancelling;
    const auto status = question ? std::string_view("Action required")
                        : unseen ? std::string_view("Ready · unseen")
                                 : snapshot.status();
    const auto label = fit_head(display_text(status, false), std::max(1, width / 2));
    const int label_width = string_width(label);
    const bool animate = running && !question && !snapshot.agent_stopped() && !snapshot.cancel_timed_out() &&
                         width > label_width + 4;
    const auto name_width = std::max(0, width - label_width - 2 - (animate ? 2 : 0));
    auto heading = fit_head(display_text((handle == active_handle_ ? "* " : "  ") + name, false), name_width);
    if (!heading.empty()) heading += "  ";
    heading += label;
    if (animate) {
      heading += ' ';
      spinners.push_back({static_cast<int>(rows.size()), render_spinner({.inverted = index == selected_choice})});
    }
    rows.push_back({std::move(heading), question || unseen ? ATTENTION : running ? ACCENT : Color::Default});
    rows.push_back({fit_head(display_text(snapshot.cwd(), false), width), MUTED});
  }
  if (rows.size() == 1) rows.push_back({filter.filtering() ? "No matching open buffers" : "No open sessions", MUTED});
  rows.push_back({});
  rows.push_back({"Saved sessions", ACCENT, true});
  int selection_height = 2;
  const bool has_saved_choices = index < static_cast<int>(choices.size());
  const auto& error = session_browser_ ? session_browser_->error : buffer_picker_->error;
  if (!error.empty()) wrap(rows, error, width, MUTED);
  if (!has_saved_choices && error.empty()) {
    const char* status = filter.filtering() ? "No matching saved sessions" : "No saved sessions to open";
    if (session_browser_ && session_browser_->waiting) {
      status = "Loading sessions…";
    } else if (session_browser_ && session_browser_->next_cursor) {
      status = filter.filtering() ? "No matches on loaded pages" : "No saved sessions on this page";
    }
    rows.push_back({status, MUTED});
  }
  for (; index < static_cast<int>(choices.size()); ++index) {
    const auto choice = choices[index];
    if (index == selected_choice) selected = static_cast<int>(rows.size());
    if (choice.saved) {
      const auto& entry = *choice.saved;
      const auto& title = entry.title && !entry.title->empty() ? *entry.title : entry.session_id;
      rows.push_back({fit_head(display_text(title, false), width)});
      rows.push_back(
          {fit_tail(display_text(entry.cwd.empty() ? "Directory required" : entry.cwd, false), width), MUTED});
    } else {
      const auto action =
          session_browser_->interaction.question() ? "Answer question to list sessions" : "Sign in to list sessions";
      rows.push_back({fit_head(action, width), ATTENTION});
      if (index == selected_choice) selection_height = 1;
    }
  }
  layout.push_back(render_menu(rows, height, selected, std::min(selection_height, height), spinners));
  return vbox(std::move(layout));
}

}  // namespace mitten::tui
