#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <ftxui/component/component.hpp>
#include <ftxui/screen/string.hpp>
#include <ftxui/screen/terminal.hpp>
#include <glaze/json.hpp>
#include <utility>

#include "session_time.hpp"
#include "tui_app.hpp"

namespace mitten::tui {

using namespace ftxui;

namespace {

std::filesystem::path normalized_directory(const std::filesystem::path& path) {
  if (!path.is_absolute()) return {};
  std::error_code error;
  auto normalized = std::filesystem::weakly_canonical(path, error);
  if (error) normalized = path.lexically_normal();
  if (normalized != normalized.root_path() && normalized.filename().empty()) normalized = normalized.parent_path();
  return normalized;
}

// The agent normalizes titles, but a title of only spaces never reaches it. Japanese input methods commonly send the
// ideographic space (U+3000).
bool blank_title(std::string_view title) {
  for (std::size_t position = 0; position < title.size();) {
    if (title.substr(position).starts_with("\u3000")) {
      position += std::string_view("\u3000").size();
    } else if (std::isspace(static_cast<unsigned char>(title[position]))) {
      ++position;
    } else {
      return false;
    }
  }
  return true;
}

bool contains_ignoring_case(std::string_view value, std::string_view query) {
  return !std::ranges::search(value, query, [](unsigned char a, unsigned char b) {
    return std::tolower(a) == std::tolower(b);
  }).empty();
}

}  // namespace

Tui::CatalogSearch::CatalogSearch() {
  input = Input(&text, "Title, directory, or session ID", text_input_options(cursor));
}

bool Tui::CatalogFilter::in_current_directory(std::string_view directory) const {
  return !normalized_cwd.empty() && (directory == cwd || normalized_directory(directory) == normalized_cwd);
}

bool Tui::CatalogFilter::matches(std::string_view id, std::string_view directory, std::string_view title) const {
  return !filtering() || contains_ignoring_case(id, search->text) || contains_ignoring_case(directory, search->text) ||
         contains_ignoring_case(title, search->text);
}

bool Tui::same_catalog_entry(const acp::SessionInfo& left, const acp::SessionInfo& right) {
  return left.session_id == right.session_id && left.cwd == right.cwd;
}

void Tui::start_catalog() {
  if (!catalog_filter_) {
    const auto cwd = active_session().cwd();
    catalog_filter_.emplace(std::string(cwd), normalized_directory(cwd), true);
  }
  auto target = manager_.open_catalog(active_session().target(), catalog_filter_->cwd);
  if (!target) {
    buffer_picker_->error = std::move(target.error());
    return;
  }
  session_browser_.emplace(*target);
}

bool Tui::catalog_needs_attention() const {
  return session_browser_ && (session_browser_->interaction.question() || session_browser_->interaction.auth_review ||
                              !catalog_auth_methods().empty());
}

bool Tui::catalog_search_available() const {
  return showing_buffer_picker() && catalog_filter_ && !close_confirmation_ && !restart_confirmation_ &&
         !title_editor_ && (!session_browser_ || !(session_browser_->confirm_delete || session_browser_->deleting));
}

void Tui::dismiss_catalog() {
  if (session_browser_) {
    manager_.close_catalog(session_browser_->target, session_browser_->query, !active_handle_);
    session_browser_.reset();
  }
  catalog_filter_.reset();
}

bool Tui::query_catalog(const std::optional<std::string>& cursor) {
  auto& browser = *session_browser_;
  const auto& filter = *catalog_filter_;
  auto result = manager_.list_sessions(browser.target, true, cursor, filter.cwd);
  if (!result) {
    browser.error = std::move(result.error());
    return false;
  }
  browser.query = std::move(*result);
  browser.request_cursor = cursor;
  browser.error.clear();
  return true;
}

void Tui::load_more_sessions() {
  if (session_browser_ && !session_browser_->waiting && session_browser_->next_cursor) {
    auto& browser = *session_browser_;
    browser.waiting = query_catalog(browser.next_cursor);
  }
}

void Tui::run_catalog_binding(std::string_view action) {
  auto& filter = *catalog_filter_;
  if (action == CATALOG_SEARCH_BINDING) {
    if (filter.search) {
      load_more_sessions();
    } else {
      filter.search.emplace();
    }
  } else {
    auto& browser = *session_browser_;
    const auto choices = buffer_choices();
    if (!choices.empty()) {
      const auto& choice = choices[selected_buffer_choice(choices)];
      if (can_delete_choice(choice)) browser.confirm_delete.emplace(*choice.saved);
    }
  }
}

void Tui::update_session_browser(SessionManager::Publication& publication) {
  if (session_browser_->target != publication.snapshot->target()) {
    session_browser_.emplace(publication.snapshot->target());
    buffer_picker_->selected_saved.reset();
    buffer_picker_->catalog_interaction = false;
  }
  auto& browser = *session_browser_;
  browser.interaction.apply_snapshot(publication.snapshot);
  browser.target = publication.snapshot->target();
  const auto state = publication.snapshot->state();
  if (state == State::Failed || state == State::AuthenticationRequired) {
    if (state == State::AuthenticationRequired) browser.requested = false;
    browser.query.reset();
    browser.query_titles.clear();
    browser.waiting = false;
    bool diagnostic = false;
    for (const auto& event : publication.events) {
      if (const auto* message = std::get_if<Message>(&event); message && message->role == Message::Role::System) {
        browser.error = message->text.substr(0, message->text.find('\n'));
        diagnostic = true;
      }
    }
    if (!diagnostic && browser.error.empty()) browser.error = std::string(publication.snapshot->status());
  }
  if (state == State::Failed || state == State::AuthenticationRequired || state == State::Authenticating ||
      state == State::Starting || state == State::CreatingSession || state == State::LoadingSession) {
    return;
  }
  if (!browser.requested) {
    browser.requested = true;
    if (!browser.snapshot()->can_reopen_sessions() && !browser.snapshot()->can_delete_sessions()) {
      browser.error = "This agent does not support reopening sessions.";
      browser.waiting = false;
      return;
    }
    browser.waiting = query_catalog(browser.request_cursor);
    return;
  }
  if (browser.deleting && state != State::DeletingSession) {
    if (publication.deleted_session) {
      std::erase_if(browser.entries,
                    [&](const auto& entry) { return entry.session.session_id == *publication.deleted_session; });
    }
    browser.deleting = false;
  }
  auto& reply = publication.catalog_reply;
  if (!browser.query || !reply || reply->query != *browser.query) return;
  browser.query.reset();
  browser.request_cursor.reset();
  if (auto& page = reply->result) {
    const auto& filter = *catalog_filter_;
    for (auto& session : page->sessions) {
      const bool in_current_directory = filter.in_current_directory(session.cwd);
      if (std::ranges::none_of(browser.entries, [&](const auto& entry) {
            return same_catalog_entry(entry.session, session);
          })) {
        auto directory = normalized_directory(session.cwd).string();
        browser.entries.push_back({std::move(session), in_current_directory, std::move(directory)});
      }
    }
    std::ranges::sort(browser.entries, [](const CatalogEntry& a, const CatalogEntry& b) {
      if (a.in_current_directory != b.in_current_directory) return a.in_current_directory;
      if (a.directory.empty() != b.directory.empty()) return !a.directory.empty();
      if (a.directory != b.directory) return a.directory < b.directory;
      auto left = activity_time(a.session.updated_at);
      auto right = activity_time(b.session.updated_at);
      if (left != right) return left > right;
      return std::tie(a.session.session_id, a.session.cwd) < std::tie(b.session.session_id, b.session.cwd);
    });
    browser.next_cursor = std::move(page->next_cursor);
    for (const auto& [target, title] : browser.query_titles) browser.rename_rows(target, title);
  } else {
    browser.error = std::move(reply->result.error());
  }
  browser.query_titles.clear();
  browser.waiting = false;
}

bool Tui::handle_catalog_filter(const Event& event) {
  auto& filter = *catalog_filter_;
  if (event == Event::Tab) {
    filter.all = !filter.all;
    return true;
  }
  const bool navigation = event == Event::ArrowUp || event == Event::ArrowDown || event == Event::CtrlP ||
                          event == Event::CtrlN || event == Event::PageUp || event == Event::PageDown;
  if (!filter.search || navigation || event == Event::Return || is_shift_enter(event)) return false;
  auto& search = *filter.search;
  if (!handle_text_editing(event, {search.text, search.cursor, search.input})) search.input->OnEvent(event);
  return true;
}

void Tui::handle_sessions(const Event& event) {
  auto& browser = *session_browser_;
  auto& filter = *catalog_filter_;
  if (browser.confirm_delete) {
    auto& coverage = browser.confirm_delete->coverage;
    const auto [width, height] = terminal_size_();
    const int page = std::max(1, pane_height_ - 1);
    if (event == Event::PageUp) coverage.top = std::max(0, coverage.top - page);
    if (event == Event::PageDown) coverage.top = std::min(coverage.bottom, coverage.top + page);
    if (event == Event::Character('y') && coverage.reviewed && coverage.matches_terminal(width, height)) {
      auto target = std::move(std::exchange(browser.confirm_delete, {})->target);
      const auto choices = buffer_choices();
      if (!std::ranges::any_of(choices, [&](const auto& choice) {
            return can_delete_choice(choice) && same_catalog_entry(*choice.saved, target);
          })) {
        browser.error = "The saved session changed before deletion was confirmed.";
        return;
      }
      auto result = manager_.delete_history(browser.target, std::move(target.session_id));
      browser.deleting = result.value_or(false);
      if (!result) browser.error = std::move(result.error());
    } else if (event == Event::Escape || event == Event::CtrlC || event == Event::Character('n')) {
      browser.confirm_delete.reset();
    }
    return;
  }
  if (event == Event::Escape || event == Event::CtrlC) {
    if (event == Event::Escape && filter.search && (catalog_search_available() || browser.deleting)) {
      filter.search.reset();
    } else if (buffer_picker_) {
      buffer_picker_->catalog_interaction = false;
    } else {
      dismiss_catalog();
    }
    return;
  }
  if (const auto methods = catalog_auth_methods(); !methods.empty()) {
    browser.auth_selected = move_selection(event, browser.auth_selected, static_cast<int>(methods.size()),
                                           std::max(1, pane_height_ - 2));
    if (event == Event::Return) authenticate(methods[browser.auth_selected]->id);
    return;
  }
}

Elements Tui::render_catalog_filter(std::string_view heading, int width, int& height) const {
  const auto& filter = *catalog_filter_;
  Elements layout;
  if (!filter.search || height > 1) {
    const std::string scope = std::string(heading) + (filter.all ? " · all directories" : " · current directory");
    layout.push_back(text(fit_head(scope, width)) | style(StyleRole::Heading));
    --height;
  }
  if (height > (filter.search ? 2 : 1)) {
    layout.push_back(text(fit_tail(display_text(filter.cwd, false), width)) | style(StyleRole::Secondary));
    --height;
  }
  if (filter.search) {
    layout.push_back(hbox({text("Search ") | style(StyleRole::Heading), filter.search->input->Render() | flex}) |
                     size(HEIGHT, EQUAL, 1));
    --height;
  }
  return layout;
}

Tui::TitleEditor::TitleEditor(SessionTarget sender, std::string session_id, std::string directory, std::string title)
    : sender(sender),
      session_id(std::move(session_id)),
      directory(std::move(directory)),
      text(std::move(title)),
      cursor(static_cast<int>(text.size())) {
  input = Input(&text, "Session title", text_input_options(cursor));
}

const SessionSnapshot* Tui::title_sender(const SessionSnapshot* open) const {
  if (open && open->can_set_title() && !open->attached_session().id.empty()) return open;
  const auto* catalog = session_browser_ ? session_browser_->snapshot() : nullptr;
  if (catalog && catalog->can_set_title() && (!open || catalog->identity() == open->identity())) return catalog;
  return nullptr;
}

bool Tui::can_rename(const BufferChoice& choice) const {
  if (choice.saved) return title_sender(nullptr) != nullptr;
  if (!choice.handle) return false;
  const auto& snapshot = *views_.at(choice.handle).snapshot;
  return !snapshot.session_id().empty() && title_sender(&snapshot);
}

void Tui::edit_title(const SessionSnapshot* open, std::string_view session_id, std::string_view directory,
                     const std::optional<std::string>& title) {
  const auto* sender = title_sender(open);
  if (session_id.empty()) {
    binding_notice_ = "Wait until the session is open to rename it.";
  } else if (!sender) {
    binding_notice_ = "This agent does not support renaming sessions.";
  } else {
    title_editor_.emplace(sender->target(), std::string(session_id), std::string(directory), title.value_or(""));
  }
}

void Tui::edit_choice_title(const BufferChoice& choice) {
  if (choice.saved) {
    edit_title(nullptr, choice.saved->session_id, choice.saved->cwd, choice.saved->title);
  } else if (choice.handle) {
    const auto& snapshot = *views_.at(choice.handle).snapshot;
    edit_title(&snapshot, snapshot.session_id(), snapshot.cwd(), snapshot.session_metadata().title);
  }
}

void Tui::handle_title_editor(const Event& event) {
  auto& editor = *title_editor_;
  if (event == Event::Escape || event == Event::CtrlC) {
    title_editor_.reset();
    return;
  }
  if (event != Event::Return) {
    if (!handle_text_editing(event, {editor.text, editor.cursor, editor.input})) editor.input->OnEvent(event);
    editor.error.clear();
    return;
  }
  if (blank_title(editor.text)) {
    editor.error = "Enter a title.";
    return;
  }
  auto sent = manager_.set_title(editor.sender, {editor.session_id, editor.directory}, editor.text);
  if (!sent || !*sent) {
    editor.error = sent ? "Could not send the title to the agent." : std::move(sent.error());
    return;
  }
  title_editor_.reset();
  binding_notice_ = "Renaming the session…";
}

void Tui::apply_title_change(const SessionTitleChange& outcome) {
  const auto& [target, title] = outcome.change;
  if (!title) {
    binding_notice_ = "Could not rename the session. " + title.error();
    return;
  }
  binding_notice_ = "Renamed the session to " + *title;
  const auto* catalog = session_browser_ ? session_browser_->snapshot() : nullptr;
  if (!catalog || catalog->identity() != outcome.agent) return;
  session_browser_->rename_rows(target, *title);
  if (session_browser_->query) session_browser_->query_titles.emplace_back(target, *title);
}

void Tui::SessionBrowser::rename_rows(const acp::TitleTarget& target, const std::string& title) {
  // Catalog rows are keyed by session ID and directory.
  for (auto& entry : entries) {
    if (entry.session.session_id == target.session_id && entry.session.cwd == target.cwd) entry.session.title = title;
  }
}

Element Tui::render_title_editor(int width) const {
  const auto& editor = *title_editor_;
  Elements layout{text(fit_head("Rename session", width)) | style(StyleRole::Heading)};
  if (pane_height_ > 2) {
    const auto& location = editor.directory.empty() ? editor.session_id : editor.directory;
    layout.push_back(text(fit_tail(display_text(location, false), width)) | style(StyleRole::Secondary));
  }
  layout.push_back(hbox({text("Title ") | style(StyleRole::Heading), editor.input->Render() | flex}) |
                   size(HEIGHT, EQUAL, 1));
  if (!editor.error.empty()) {
    layout.push_back(text(fit_head(display_text(editor.error, false), width)) | style(StyleRole::Warning));
  }
  return vbox(std::move(layout));
}

Element Tui::render_sessions(int width, int terminal_height) {
  auto& browser = *session_browser_;
  std::vector<Row> rows;
  if (browser.confirm_delete) {
    auto& review = *browser.confirm_delete;
    const auto& target = review.target;
    wrap(rows, "Remove this session from the session list?", width, StyleRole::Warning, {}, true);
    if (target.title) wrap(rows, display_text(*target.title, false), width);
    const auto id = glz::write_json(target.session_id);
    if (!id) {
      wrap(rows, "Could not display the session ID.", width, StyleRole::Warning);
      return render_rows(rows, 0, pane_height_);
    }
    wrap(rows, *id, width, StyleRole::Plain, "Session  ");
    wrap(rows, display_text(target.cwd, false), width, StyleRole::Secondary);
    review.coverage.update(width, static_cast<int>(rows.size()), pane_height_, width, terminal_height);
    return render_rows(rows, review.coverage.top, pane_height_);
  }
  if (browser.snapshot() && browser.snapshot()->catalog_only()) {
    if (browser.snapshot()->state() == State::AuthenticationRequired) {
      rows.push_back({"Sign in to list sessions", StyleRole::Heading});
      if (!browser.error.empty()) wrap(rows, browser.error, width, StyleRole::Warning);
      const int first = static_cast<int>(rows.size());
      const auto methods = catalog_auth_methods();
      for (const auto* method : methods) {
        auto label = method->name;
        if (method->type == "terminal") label += " (terminal)";
        rows.push_back({fit_head(display_text(label, false), width)});
      }
      if (methods.empty()) {
        rows.push_back({"No sign-in methods available", StyleRole::Secondary});
        return render_menu(rows, pane_height_, -1);
      }
      return render_menu(rows, pane_height_, first + browser.auth_selected);
    }
    if (browser.snapshot()->state() == State::Authenticating) {
      rows.push_back({"Signing in…", StyleRole::Heading});
      return render_menu(rows, pane_height_, -1);
    }
  }
  return text("Loading sessions…");
}

}  // namespace mitten::tui
