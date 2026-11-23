#include <algorithm>
#include <utility>

#include "tui_app.hpp"

namespace mitten::tui {

using namespace ftxui;

void Tui::show_catalog() {
  ++navigation_sequence_;
  buffer_picker_.reset();
  dismiss_catalog();
  start_catalog(false);
}

void Tui::start_catalog(bool all) {
  auto target = manager_.open_catalog(active_session().target(), std::string(active_session().cwd()));
  if (!target) {
    if (buffer_picker_) {
      buffer_picker_->error = std::move(target.error());
    } else {
      say(std::move(target.error()));
    }
    return;
  }
  session_browser_.emplace(*target, std::string(active_session().cwd()));
  session_browser_->all = all;
}

bool Tui::catalog_needs_attention() const {
  return session_browser_ && (session_browser_->interaction.question() || session_browser_->interaction.auth_review ||
                              !catalog_auth_methods().empty());
}

void Tui::dismiss_catalog() {
  if (session_browser_) {
    manager_.close_catalog(session_browser_->target, session_browser_->query);
    session_browser_.reset();
  }
}

bool Tui::query_catalog(bool all, const std::optional<std::string>& cursor) {
  auto& browser = *session_browser_;
  const auto result = manager_.command(
      browser.target, [&](acp_v1::Session& session) { return session.list_sessions(all, cursor, browser.cwd); });
  if (!result || !*result) {
    browser.error = result ? result->error() : result.error();
    return false;
  }
  browser.query = **result;
  browser.request_cursor = cursor;
  browser.error.clear();
  return true;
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
    browser.waiting = query_catalog(browser.all, browser.request_cursor);
    return;
  }
  if (browser.deleting && state != State::DeletingSession) {
    if (publication.deleted_session) {
      std::erase_if(browser.entries,
                    [&](const auto& entry) { return entry.session_id == *publication.deleted_session; });
      browser.selected = std::clamp(browser.selected, 0, std::max(0, static_cast<int>(browser.entries.size()) - 1));
    }
    browser.deleting = false;
  }
  auto& reply = publication.catalog_reply;
  if (!browser.query || !reply || reply->query != *browser.query) return;
  browser.query.reset();
  browser.request_cursor.reset();
  if (auto& page = reply->result) {
    for (auto& entry : page->sessions) {
      if (std::ranges::none_of(browser.entries, [&](const auto& existing) {
            return existing.session_id == entry.session_id && existing.cwd == entry.cwd;
          })) {
        browser.entries.push_back(std::move(entry));
      }
    }
    browser.next_cursor = std::move(page->next_cursor);
  } else {
    browser.error = std::move(reply->result.error());
  }
  browser.waiting = false;
}

void Tui::handle_sessions(const Event& event) {
  auto& browser = *session_browser_;
  if (browser.confirm_delete) {
    if (event == Event::Character('y')) {
      browser.confirm_delete = false;
      auto result = manager_.delete_history(browser.target, browser.entries[browser.selected].session_id);
      browser.deleting = result.value_or(false);
      if (!result) say(std::move(result.error()));
    } else if (event == Event::Escape || event == Event::CtrlC || event == Event::Character('n')) {
      browser.confirm_delete = false;
    }
    return;
  }
  if (event == Event::Escape || event == Event::CtrlC) {
    if (buffer_picker_) {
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
  if (browser.deleting) return;
  if (event == Event::Tab && browser.requested) {
    const bool all = !browser.all;
    if (query_catalog(all)) {
      browser.all = all;
      browser.entries.clear();
      browser.next_cursor.reset();
      browser.selected = 0;
      browser.waiting = true;
    }
    return;
  }
  if (browser.waiting) return;
  if (event == Event::Character('n') && browser.next_cursor) {
    browser.waiting = query_catalog(browser.all, browser.next_cursor);
    return;
  }
  if (browser.entries.empty()) {
    return;
  }
  browser.selected =
      move_selection(event, browser.selected, static_cast<int>(browser.entries.size()), std::max(1, pane_height_ / 2));
  if (event == Event::Return) {
    const auto all = browser.all;
    auto saved = browser.entries[browser.selected];
    dismiss_catalog();
    open_saved(std::move(saved), all);
  } else if ((browser.snapshot() && browser.snapshot()->can_delete_sessions()) &&
             (event == Event::Character('d') || event == Event::Delete)) {
    browser.confirm_delete = true;
  }
}

Element Tui::render_sessions(int width) const {
  const auto& browser = *session_browser_;
  std::vector<Row> rows;
  if (browser.confirm_delete) {
    const auto& target = browser.entries[browser.selected];
    wrap(rows, "Remove this session from the session list?", width, ATTENTION, true);
    if (target.title) wrap(rows, *target.title, width);
    wrap(rows, "Session  " + target.session_id, width);
    wrap(rows, target.cwd, width, MUTED);
    return render_menu(rows, pane_height_, -1);
  }
  if (browser.snapshot() && browser.snapshot()->catalog_only()) {
    if (browser.snapshot()->state() == State::AuthenticationRequired) {
      rows.push_back({"Sign in to list sessions", ACCENT, true});
      if (!browser.error.empty()) wrap(rows, browser.error, width, ATTENTION);
      const int first = static_cast<int>(rows.size());
      const auto methods = catalog_auth_methods();
      for (const auto* method : methods) {
        auto label = method->name;
        if (method->type == "terminal") label += " (terminal)";
        rows.push_back({fit_head(display_text(label, false), width)});
      }
      if (methods.empty()) {
        rows.push_back({"No sign-in methods available", MUTED});
        return render_menu(rows, pane_height_, -1);
      }
      return render_menu(rows, pane_height_, first + browser.auth_selected);
    }
    if (browser.snapshot()->state() == State::Authenticating) {
      rows.push_back({"Signing in…", ACCENT, true});
      return render_menu(rows, pane_height_, -1);
    }
  }
  rows.push_back({browser.all ? "Sessions · all directories" : "Sessions · current directory", ACCENT, true});
  if (!browser.error.empty()) {
    wrap(rows, browser.error, width, ATTENTION);
  } else if (browser.entries.empty()) {
    rows.push_back({browser.waiting ? "Loading sessions…" : "No sessions found", MUTED});
  }
  const int first = static_cast<int>(rows.size());
  const auto& metadata = active_session().session_metadata();
  for (const auto& entry : browser.entries) {
    const bool active = entry.session_id == active_session().session_id();
    const auto& title = active && metadata.title ? metadata.title : entry.title;
    const auto& timestamp = active && metadata.updated_at ? metadata.updated_at : entry.updated_at;
    rows.push_back({display_text(title && !title->empty() ? *title : entry.session_id, false)});
    auto details = display_text(entry.cwd, false);
    if (timestamp && !timestamp->empty()) details += "  " + display_text(*timestamp, false);
    rows.push_back({fit_tail(std::move(details), width), MUTED});
  }
  const int selected = browser.entries.empty() ? -1 : first + browser.selected * 2;
  return render_menu(rows, pane_height_, selected, 2);
}

}  // namespace mitten::tui
