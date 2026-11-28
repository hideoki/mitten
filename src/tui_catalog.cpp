#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <ftxui/component/component.hpp>
#include <ftxui/screen/string.hpp>
#include <utility>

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

bool Tui::same_catalog_entry(const acp_v1::SessionInfo& left, const acp_v1::SessionInfo& right) {
  return left.session_id == right.session_id && left.cwd == right.cwd;
}

std::vector<const acp_v1::SessionInfo*> Tui::SessionBrowser::matches(const CatalogFilter& filter,
                                                                   std::string_view active_id,
                                                                   const acp_v1::SessionMetadata& metadata) const {
  std::vector<const acp_v1::SessionInfo*> result;
  for (const auto& [entry, in_current_directory] : entries) {
    const auto& title = entry.session_id == active_id && metadata.title ? metadata.title : entry.title;
    if ((filter.all || in_current_directory) && filter.matches(entry.session_id, entry.cwd,
                                                              title ? std::string_view(*title) : std::string_view{})) {
      result.push_back(&entry);
    }
  }
  return result;
}

int Tui::SessionBrowser::selected_index(std::span<const acp_v1::SessionInfo* const> matches) const {
  if (!selection) return 0;
  const auto found = std::ranges::find_if(matches, [&](const auto* entry) {
    return same_catalog_entry(*entry, *selection);
  });
  return found == matches.end() ? 0 : static_cast<int>(found - matches.begin());
}

void Tui::show_catalog() {
  ++navigation_sequence_;
  close_palette();
  buffer_picker_.reset();
  dismiss_catalog();
  start_catalog(false);
}

void Tui::start_catalog(bool all) {
  if (!catalog_filter_) {
    const auto cwd = active_session().cwd();
    catalog_filter_.emplace(std::string(cwd), normalized_directory(cwd), all);
  }
  auto target = manager_.open_catalog(active_session().target(), catalog_filter_->cwd);
  if (!target) {
    if (buffer_picker_) {
      buffer_picker_->error = std::move(target.error());
    } else {
      catalog_filter_.reset();
      say(std::move(target.error()));
    }
    return;
  }
  session_browser_.emplace(*target);
}

bool Tui::catalog_needs_attention() const {
  return session_browser_ && (session_browser_->interaction.question() || session_browser_->interaction.auth_review ||
                              !catalog_auth_methods().empty());
}

bool Tui::catalog_search_available() const {
  if (!catalog_filter_ || close_confirmation_) return false;
  if (showing_buffer_picker()) return true;
  if (!session_browser_ || catalog_needs_attention()) return false;
  const auto& browser = *session_browser_;
  if (browser.confirm_delete || browser.deleting) return false;
  return !browser.snapshot() || (browser.snapshot()->state() != State::AuthenticationRequired &&
                                  browser.snapshot()->state() != State::Authenticating);
}

void Tui::dismiss_catalog() {
  if (session_browser_) {
    manager_.close_catalog(session_browser_->target, session_browser_->query);
    session_browser_.reset();
  }
  catalog_filter_.reset();
}

bool Tui::query_catalog(const std::optional<std::string>& cursor) {
  auto& browser = *session_browser_;
  const auto& filter = *catalog_filter_;
  const bool all = buffer_picker_ || filter.all;
  auto result = manager_.list_sessions(browser.target, all, cursor, filter.cwd);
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
    const auto matches = browser.matches(filter, active_session().session_id(), active_session().session_metadata());
    if (!matches.empty()) browser.confirm_delete = *matches[browser.selected_index(matches)];
  }
}

void Tui::update_session_browser(SessionManager::Publication& publication) {
  auto& browser = *session_browser_;
  browser.interaction.apply_snapshot(publication.snapshot);
  browser.target = publication.snapshot->target();
  const auto state = publication.snapshot->state();
  if (state == State::Failed || state == State::AuthenticationRequired) {
    if (state == State::AuthenticationRequired) browser.requested = false;
    browser.query.reset();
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
    if (buffer_picker_ && !browser.snapshot()->can_reopen_sessions()) {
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
      if (browser.selection && browser.selection->session_id == *publication.deleted_session) browser.selection.reset();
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
      const bool in_current_directory = (buffer_picker_ || !filter.all) && filter.in_current_directory(session.cwd);
      if (!buffer_picker_ && !filter.all && !in_current_directory) continue;
      if (std::ranges::none_of(browser.entries, [&](const auto& entry) {
            return same_catalog_entry(entry.session, session);
          })) {
        browser.entries.push_back({std::move(session), in_current_directory});
      }
    }
    browser.next_cursor = std::move(page->next_cursor);
  } else {
    browser.error = std::move(reply->result.error());
  }
  browser.waiting = false;
}

bool Tui::handle_catalog_filter(const Event& event) {
  auto& filter = *catalog_filter_;
  if (event == Event::Tab) {
    filter.all = !filter.all;
    // The switcher keeps the all-directory pages so changing scope never evicts a cached choice.
    if (!buffer_picker_ && session_browser_->requested) {
      auto& browser = *session_browser_;
      if (query_catalog()) {
        browser.entries.clear();
        browser.next_cursor.reset();
        browser.waiting = true;
      } else {
        filter.all = !filter.all;
      }
    }
    return true;
  }
  if (!filter.search && event == Event::Character('n')) {
    load_more_sessions();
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
    if (event == Event::Character('y')) {
      auto target = *std::exchange(browser.confirm_delete, {});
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
  if (!catalog_search_available() || handle_catalog_filter(event)) return;
  const bool remove = !filter.search && browser.can_delete() &&
                      (event == Event::Character('d') || event == Event::Delete);
  const auto matches = browser.matches(filter, active_session().session_id(), active_session().session_metadata());
  if (matches.empty()) return;
  const auto selected = browser.selected_index(matches);
  const bool edit_options = is_shift_enter(event) || (!filter.search && event == Event::Character('e'));
  if (event == Event::Return || edit_options) {
    const auto all = filter.all;
    auto saved = *matches[selected];
    dismiss_catalog();
    open_saved(std::move(saved), all, edit_options);
  } else if (remove) {
    browser.confirm_delete = *matches[selected];
  } else {
    const auto page_size = std::max(1, (pane_height_ - 2 - filter.search.has_value()) / 2);
    const auto moved = move_selection(event, selected, static_cast<int>(matches.size()), page_size);
    if (moved != selected) browser.selection = *matches[moved];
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

Row Tui::session_directory_row(std::string_view cwd, int width, std::string_view timestamp) {
  const auto* home = std::getenv("HOME");
  auto path = cwd.empty() ? "Directory required" : display_text(abbreviate_home(cwd, home ? home : ""), false);
  const auto activity = display_text(timestamp, false);
  const int indent = std::min(width, 2);
  const int available = width - indent;
  const int activity_width = string_width(activity);
  if (!activity.empty() && available >= activity_width + 6) {
    path = fit_tail(std::move(path), available - activity_width - 2) + "  " + activity;
  }
  return {std::string(indent, ' ') + fit_tail(std::move(path), available), StyleRole::Secondary};
}

Element Tui::render_sessions(int width) const {
  const auto& browser = *session_browser_;
  std::vector<Row> rows;
  if (browser.confirm_delete) {
    const auto& target = *browser.confirm_delete;
    wrap(rows, "Remove this session from the session list?", width, StyleRole::Warning, {}, true);
    if (target.title) wrap(rows, *target.title, width);
    wrap(rows, "Session  " + target.session_id, width);
    wrap(rows, target.cwd, width, StyleRole::Secondary);
    return render_menu(rows, pane_height_, -1);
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
  int height = pane_height_;
  auto layout = render_catalog_filter("Sessions", width, height);
  if (height <= 0) return vbox(std::move(layout));
  const auto& filter = *catalog_filter_;
  const auto& metadata = active_session().session_metadata();
  const auto matches = browser.matches(filter, active_session().session_id(), metadata);
  if (!browser.error.empty()) {
    wrap(rows, browser.error, width, StyleRole::Warning);
  } else if (matches.empty()) {
    const auto message = browser.waiting       ? "Loading sessions…"
                         : browser.next_cursor ? "No matches on loaded pages"
                         : filter.filtering() ? "No matching sessions"
                                              : "No sessions found";
    rows.push_back({message, StyleRole::Secondary});
  }
  const int first = static_cast<int>(rows.size());
  for (const auto* entry : matches) {
    const bool active = entry->session_id == active_session().session_id();
    const auto& title = active && metadata.title ? metadata.title : entry->title;
    const auto& timestamp = active && metadata.updated_at ? metadata.updated_at : entry->updated_at;
    rows.push_back({fit_head(display_text(title && !title->empty() ? *title : entry->session_id, false), width),
                    StyleRole::Plain, active});
    rows.push_back(session_directory_row(entry->cwd, width, timestamp.value_or("")));
  }
  const int selected = matches.empty() ? -1 : first + browser.selected_index(matches) * 2;
  const int selection_height = std::min(height, 2);
  layout.push_back(render_menu(rows, height, selected, selection_height));
  return vbox(std::move(layout));
}

}  // namespace mitten::tui
