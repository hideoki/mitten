#include <algorithm>
#include <array>
#include <utility>

#include "tui_app.hpp"

namespace mitten::tui {

using namespace ftxui;

namespace {

std::string keybinding_stroke(const Event& event) {
  const auto& input = event.input();
  if (input.size() == 1) {
    const char ch = input.front();
    if (ch >= 1 && ch <= 26) return "C-" + std::string(1, static_cast<char>('a' + ch - 1));
    if (event.is_character() && ch >= '!' && ch <= '~') return input;
  }
  if (input.size() == 2 && input.front() == '\x1b' && input.back() >= 'a' && input.back() <= 'z') {
    return "M-" + input.substr(1);
  }
  static const std::array function_keys{Event::F1, Event::F2, Event::F3, Event::F4,  Event::F5,  Event::F6,
                                        Event::F7, Event::F8, Event::F9, Event::F10, Event::F11, Event::F12};
  if (const auto key = std::ranges::find(function_keys, event); key != function_keys.end()) {
    return "F" + std::to_string(key - function_keys.begin() + 1);
  }
  return {};
}

Event vi_view_key(const Event& event) {
  if (event == Event::Character('j')) return Event::ArrowDown;
  if (event == Event::Character('k')) return Event::ArrowUp;
  if (event == Event::CtrlF) return Event::PageDown;
  if (event == Event::CtrlB) return Event::PageUp;
  return event;
}

}  // namespace

int Tui::move_selection(const Event& event, int selected, int count, int page_size) {
  if (event == Event::ArrowUp || event == Event::CtrlP) --selected;
  if (event == Event::ArrowDown || event == Event::CtrlN) ++selected;
  if (event == Event::PageUp) selected -= page_size;
  if (event == Event::PageDown) selected += page_size;
  return std::clamp(selected, 0, count - 1);
}

void Tui::submit() {
  const bool empty_prompt = draft_.find_first_not_of(" \r\n\t") == std::string::npos;
  if ((empty_prompt && attachments_.empty()) || !client_.submit(empty_prompt ? "" : draft_, attachments_)) {
    return;
  }
  attachments_.clear();
  transcript_.follow();
  draft_.clear();
  cursor_ = 0;
  vi_prompt_.reset();
}

void Tui::insert_draft(std::string_view text) {
  draft_.insert(static_cast<std::size_t>(cursor_), text);
  cursor_ += static_cast<int>(text.size());
  if (vi_mode_) vi_prompt_.normalize(draft_, cursor_);
}

void Tui::move_choice(int step) {
  const auto* request = client_.permission();
  if (request) {
    const int size = static_cast<int>(request->options.size());
    const int current = permission_choice_.value_or(step > 0 ? -1 : size);
    permission_choice_ = std::clamp(current + step, 0, size - 1);
    reveal_choice_ = true;
  }
}

void Tui::handle_sessions(const Event& event) {
  auto& browser = *session_browser_;
  if (browser.confirm_delete) {
    if (event == Event::Character('y')) {
      browser.confirm_delete = false;
      browser.deleting = client_.delete_session(browser.entries[browser.selected].session_id);
    } else if (event == Event::Escape || event == Event::CtrlG || event == Event::CtrlC ||
               event == Event::Character('n')) {
      browser.confirm_delete = false;
    }
    return;
  }
  if (event == Event::Escape || event == Event::CtrlG || event == Event::CtrlC) {
    session_browser_.reset();
    return;
  }
  if (browser.waiting || browser.deleting) {
    return;
  }
  if (event == Event::Tab) {
    const bool all = !browser.all;
    if (client_.list_sessions(all)) {
      session_browser_.emplace();
      session_browser_->all = all;
    }
    return;
  }
  if (event == Event::Character('n') && browser.next_cursor) {
    browser.waiting = client_.list_sessions(browser.all, browser.next_cursor);
    return;
  }
  if (browser.entries.empty()) {
    return;
  }
  browser.selected =
      move_selection(event, browser.selected, static_cast<int>(browser.entries.size()), std::max(1, pane_height_ / 2));
  if (event == Event::Return) {
    client_.load_session(browser.entries[browser.selected]);
    session_browser_.reset();
  } else if (client_.can_delete_sessions() && (event == Event::Character('d') || event == Event::Delete)) {
    browser.confirm_delete = true;
  }
}

void Tui::handle_config(const Event& event) {
  auto& browser = *config_browser_;
  if (event == Event::CtrlG || event == Event::CtrlC || (event == Event::Escape && !browser.option)) {
    config_browser_.reset();
    return;
  }
  if (event == Event::Escape) {
    browser.selected = *browser.option;
    browser.option.reset();
    return;
  }
  const auto* option = browser.option ? &browser.options[*browser.option] : nullptr;
  const auto count = option ? option->choices.size() : browser.options.size();
  browser.selected = move_selection(event, browser.selected, static_cast<int>(count), std::max(1, pane_height_ - 1));
  if (event != Event::Return) {
    return;
  }
  if (option) {
    client_.set_config(option->id, option->choices[browser.selected].value);
    config_browser_.reset();
    return;
  }
  browser.option = browser.selected;
  const auto& selected = browser.options[browser.selected];
  const auto current = std::ranges::find(selected.choices, selected.current, &acp_v1::ConfigChoice::value);
  browser.selected = current == selected.choices.end() ? 0 : static_cast<int>(current - selected.choices.begin());
}

void Tui::handle_tools(const Event& event, int scroll) {
  auto& browser = *tool_browser_;
  if (event == Event::Escape) {
    if (browser.details) {
      browser.details = false;
    } else {
      tool_browser_.reset();
    }
  } else if (browser.details) {
    browser.top = std::clamp(browser.top + scroll, 0, browser.bottom);
  } else {
    const auto count = static_cast<int>(transcript_.tools().size());
    browser.selected = move_selection(event, browser.selected, count, std::max(1, pane_height_ - 1));
    if (event == Event::Return) {
      browser.details = true;
      browser.top = 0;
    }
  }
}

void Tui::handle_help(const Event& event, int scroll) {
  auto& view = *help_view_;
  if (event == Event::Escape || event == Event::CtrlG || event == Event::CtrlC) {
    help_view_.reset();
  } else if (event == Event::Tab) {
    view = HelpView{.agent_commands = !view.agent_commands};
  } else if (event == Event::Home) {
    view.top = 0;
  } else if (event == Event::End) {
    view.top = view.bottom;
  } else {
    if (event == Event::ArrowUp || event == Event::CtrlP) scroll = -1;
    if (event == Event::ArrowDown || event == Event::CtrlN) scroll = 1;
    view.top = std::clamp(view.top + scroll, 0, view.bottom);
  }
}

bool Tui::handle_keybinding(const Event& event, bool local_allowed) {
  if (event.is_mouse() || event.is_cursor_position() || event.is_cursor_shape()) return false;
  const auto stroke = keybinding_stroke(event);
  if (!stroke.empty() || event.is_character() || event == Event::Escape) binding_notice_.clear();
  const auto first = std::exchange(pending_key_, {});
  const auto sequence = first.empty() ? stroke : first + " " + stroke;
  if (const auto binding = keybindings_.find(sequence);
      binding != keybindings_.end() && (local_allowed || binding->second == "quit")) {
    const auto command = std::ranges::find(LOCAL_COMMANDS, binding->second, &CommandSuggestion::name);
    if (command->accepts_argument) {
      open_palette(binding->second + " ");
    } else {
      run_local_command(command->name, {});
    }
    return true;
  }
  if (!first.empty()) {
    if (event != Event::Escape && event != Event::CtrlG && event != Event::CtrlC) {
      binding_notice_ = "Unbound key sequence " + (stroke.empty() ? first : sequence);
    }
    return true;
  }
  if (stroke.empty()) return false;
  const auto prefix = stroke + " ";
  for (auto binding = keybindings_.lower_bound(prefix);
       binding != keybindings_.end() && binding->first.starts_with(prefix); ++binding) {
    if (local_allowed || binding->second == "quit") {
      pending_key_ = stroke;
      return true;
    }
  }
  return false;
}

bool Tui::handle(Event event) {
  update();
  if (event == Event::Custom) return true;
  const auto* permission = client_.permission();
  const auto* url = client_.url_elicitation();
  auto* editor = active_form_editor();
  const bool modal =
      permission || url || editor || auth_review_ || session_browser_ || config_browser_ || tool_browser_ || help_view_;
  const bool pending_g = std::exchange(vi_pending_g_, false);
  if (handle_keybinding(event, !modal && !palette_open_)) return true;

  if (vi_mode_ && modal && (permission || !editor || editor->mode != FormEditor::Mode::Text)) {
    event = vi_view_key(event);
  }
  if (vi_mode_ && !modal && !palette_open_ && !vi_prompt_.inserting()) {
    if (event == Event::Character(':') || event == Event::Character('g') || event == Event::Character('G')) {
      vi_prompt_.escape(draft_, cursor_);
      if (event == Event::Character(':')) open_palette({}, true);
      if (event == Event::Character('G')) transcript_.follow();
      if (event == Event::Character('g')) {
        if (pending_g) transcript_.first_page();
        else vi_pending_g_ = true;
      }
      return true;
    }
  }
  if (url && !permission) {
    handle_url(event, *url);
    return true;
  }
  if (editor && !permission) {
    handle_form(event, *editor);
    return true;
  }
  if (auth_review_ && !permission) {
    handle_auth_review(event);
    return true;
  }
  if (session_browser_) {
    handle_sessions(event);
    return true;
  }
  if (config_browser_) {
    handle_config(event);
    return true;
  }
  if (!modal) {
    if (palette_open_) {
      handle_palette(event);
      return true;
    }
    if (event == Event::AltX) {
      open_palette();
      return true;
    }
  }
  int scroll = 0;
  if (vi_mode_ && !modal && !vi_prompt_.inserting()) {
    if (event == Event::CtrlU) scroll = -std::max(1, pane_height_ / 2);
    if (event == Event::CtrlD) scroll = std::max(1, pane_height_ / 2);
    if (event == Event::CtrlY) scroll = -1;
    if (event == Event::CtrlE) scroll = 1;
    if (event == Event::CtrlB) event = Event::PageUp;
    if (event == Event::CtrlF) event = Event::PageDown;
  }
  if (vi_mode_ && !permission && tool_browser_ && tool_browser_->details) {
    if (event == Event::ArrowUp) scroll = -1;
    if (event == Event::ArrowDown) scroll = 1;
  }
  if (event == Event::PageUp || event == Event::AltV) scroll = -std::max(1, pane_height_ - 1);
  if (event == Event::PageDown || event == Event::CtrlV) scroll = std::max(1, pane_height_ - 1);
  if (event.is_mouse() && event.mouse().button == Mouse::WheelUp) scroll = -3;
  if (event.is_mouse() && event.mouse().button == Mouse::WheelDown) scroll = 3;
  if (help_view_ && !client_.permission()) {
    handle_help(event, scroll);
    return true;
  }
  if (event == Event::CtrlG || event == Event::CtrlC) {
    client_.cancel();
    return true;
  }
  if (scroll != 0) {
    if (client_.permission()) {
      permission_top_ = std::clamp(permission_top_ + scroll, 0, permission_bottom_);
    } else if (tool_browser_) {
      handle_tools(event, scroll);
    } else {
      transcript_.scroll(scroll);
    }
    return true;
  }

  if (client_.permission()) {
    if (event == Event::ArrowUp || event == Event::CtrlP) move_choice(-1);
    if (event == Event::ArrowDown || event == Event::CtrlN || event == Event::Tab) move_choice(1);
    if (event == Event::Return && permission_choice_) {
      client_.choose_permission(static_cast<std::size_t>(*permission_choice_));
      permission_choice_.reset();
      permission_top_ = 0;
    }
    return true;
  }
  if (tool_browser_) {
    handle_tools(event, 0);
    return true;
  }

  if (event == Event::Special("\x1b>")) {
    transcript_.follow();
    return true;
  }
  if (event == Event::Return) {
    submit();
    return true;
  }
  if (event == Event::Tab) {
    const auto matches = agent_suggestions();
    if (!matches.empty()) {
      const auto& first = matches.front();
      draft_ = "/" + std::string(first.name);
      if (first.accepts_argument) {
        draft_ += ' ';
      }
      cursor_ = static_cast<int>(draft_.size());
      if (vi_mode_) vi_prompt_.normalize(draft_, cursor_);
    }
    return true;
  }

  if (vi_mode_) {
    if (event == Event::Escape) {
      vi_prompt_.escape(draft_, cursor_);
      return true;
    }
    if (!vi_prompt_.inserting()) {
      const bool down = event == Event::Character('j') || event == Event::ArrowDown;
      const bool up = event == Event::Character('k') || event == Event::ArrowUp;
      if (down || up) {
        vi_prompt_.escape(draft_, cursor_);
        const auto position = static_cast<std::size_t>(cursor_);
        const bool has_line = down ? draft_.find('\n', position) != std::string::npos
                                   : position > 0 && draft_.rfind('\n', position - 1) != std::string::npos;
        if (has_line) input_->OnEvent(down ? Event::ArrowDown : Event::ArrowUp);
        vi_prompt_.normalize(draft_, cursor_);
      } else if (event == Event::ArrowLeft || event == Event::ArrowRight) {
        vi_prompt_.command(event == Event::ArrowLeft ? 'h' : 'l', draft_, cursor_);
      } else if (event.is_character()) {
        vi_prompt_.command(event.input().size() == 1 ? event.input().front() : '\0', draft_, cursor_);
      }
      return true;
    }
  }

  if (event == Event::CtrlO) {
    draft_.insert(static_cast<std::size_t>(cursor_++), 1, '\n');
    return true;
  }
  if (event == Event::CtrlA || event == Event::CtrlE || event == Event::CtrlK) {
    const auto position = static_cast<std::size_t>(cursor_);
    const auto newline = draft_.find('\n', position);
    const auto end = std::min(draft_.size(), newline);
    if (event == Event::CtrlA) {
      const auto previous = position == 0 ? std::string::npos : draft_.rfind('\n', position - 1);
      cursor_ = previous == std::string::npos ? 0 : static_cast<int>(previous + 1);
    } else if (event == Event::CtrlE) {
      cursor_ = static_cast<int>(end);
    } else {
      const auto length = end == position && newline != std::string::npos ? 1 : end - position;
      kill_buffer_ = draft_.substr(position, length);
      draft_.erase(position, length);
    }
    return true;
  }
  if (event == Event::CtrlY) {
    insert_draft(kill_buffer_);
    return true;
  }
  if (event == Event::CtrlB) return input_->OnEvent(Event::ArrowLeft);
  if (event == Event::CtrlF) return input_->OnEvent(Event::ArrowRight);
  if (event == Event::CtrlP) return input_->OnEvent(Event::ArrowUp);
  if (event == Event::CtrlN) return input_->OnEvent(Event::ArrowDown);
  if (event == Event::AltB) return input_->OnEvent(Event::ArrowLeftCtrl);
  if (event == Event::AltF) return input_->OnEvent(Event::ArrowRightCtrl);
  if (event == Event::CtrlH) return input_->OnEvent(Event::Backspace);
  if (event == Event::CtrlD) return input_->OnEvent(Event::Delete);
  return false;
}

}  // namespace mitten::tui
