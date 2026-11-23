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
  if (!handle) active_view().welcome.emplace();
  ++navigation_sequence_;
  palette_open_ = false;
  pending_key_.clear();
  help_view_.reset();
  dismiss_catalog();
  close_confirmation_.reset();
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
    if ((generation_changed || view.snapshot->can_cancel() != next->can_cancel()) &&
        pending_key_ == TURN_CANCEL_PREFIX) {
      pending_key_.clear();
    }
  }
  view.apply_snapshot(next);
  if (publication.reset_transcript) {
    view.transcript = Transcript{};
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
  const auto previous = active_view().snapshot;
  auto publications = manager_.read_all();
  for (auto& [handle, publication] : publications) {
    if (!publication.snapshot->catalog_only()) apply_publication(views_[handle], publication);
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
      dismiss_catalog();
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

void Tui::show_catalog() {
  ++navigation_sequence_;
  buffer_picker_.reset();
  dismiss_catalog();
  auto target = manager_.open_catalog(active_session().target(), std::string(active_session().cwd()));
  if (!target) {
    say(std::move(target.error()));
    return;
  }
  session_browser_.emplace(*target, std::string(active_session().cwd()));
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

Tui::InteractionView* Tui::interaction_view() {
  if (!session_browser_) return &active_view();
  auto& browser = *session_browser_;
  return browser.snapshot() ? &browser.interaction : nullptr;
}

void Tui::show_buffers() {
  ++navigation_sequence_;
  dismiss_catalog();
  palette_open_ = false;
  buffer_picker_ = active_handle_;
}

bool Tui::handle_buffers(const ftxui::Event& event) {
  using ftxui::Event;
  if (close_confirmation_) {
    if (event == Event::Character('y')) {
      const auto target = *std::exchange(close_confirmation_, {});
      if (auto result = manager_.close(target); !result) say(std::move(result.error()));
    } else if (event == Event::Character('n') || event == Event::Escape || event == Event::CtrlC) {
      close_confirmation_.reset();
    }
    return true;
  }
  if (!buffer_picker_) return false;
  if (event == Event::Escape || event == Event::CtrlC) {
    buffer_picker_.reset();
    return true;
  }
  auto start = std::next(views_.begin());
  if (start == views_.end()) return true;
  auto current = views_.lower_bound(*buffer_picker_);
  if (current == views_.end()) current = std::prev(views_.end());
  if (!current->first) current = start;
  if ((event == Event::ArrowUp || event == Event::CtrlP) && current != start) --current;
  if ((event == Event::ArrowDown || event == Event::CtrlN) && std::next(current) != views_.end()) ++current;
  *buffer_picker_ = current->first;
  if (event == Event::Return) {
    select_buffer(current->first);
    buffer_picker_.reset();
  }
  return true;
}

ftxui::Element Tui::render_buffers(int width) {
  using namespace ftxui;
  if (close_confirmation_) {
    std::vector<Row> rows;
    wrap(rows, "Discard unsent draft and attachments and close this buffer?", width, ATTENTION, true);
    return render_rows(rows, 0, pane_height_);
  }
  std::vector<Row> rows{{"Open buffers", ACCENT, true}};
  int selected = -1;
  for (const auto& [handle, view] : views_) {
    if (!handle) continue;
    if (*buffer_picker_ == handle || (selected < 0 && *buffer_picker_ < handle)) {
      selected = static_cast<int>(rows.size());
    }
    const auto& snapshot = *view.snapshot;
    const auto& title = snapshot.session_metadata().title;
    const auto name = title && !title->empty()        ? *title
                      : snapshot.session_id().empty() ? std::string("New session")
                                                      : std::string(snapshot.session_id());
    const bool question = snapshot.permission() || snapshot.form() || snapshot.url_elicitation() ||
                          snapshot.state() == State::AuthenticationRequired;
    const auto status = question ? std::string_view("Action required") : snapshot.status();
    rows.push_back(
        {fit_head(display_text((handle == active_handle_ ? "* " : "  ") + name + "  " + std::string(status), false),
                  width),
         question ? ATTENTION : Color::Default});
    rows.push_back({fit_head(display_text(snapshot.cwd(), false), width), MUTED});
  }
  if (rows.size() == 1) rows.push_back({"No open sessions", MUTED});
  return render_menu(rows, pane_height_, selected, 2);
}

}  // namespace mitten::tui
