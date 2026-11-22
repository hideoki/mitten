#include <algorithm>
#include <utility>

#include "tui_app.hpp"

namespace mitten::tui {

using namespace ftxui;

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
}

void Tui::insert_draft(std::string_view text) {
  draft_.insert(static_cast<std::size_t>(cursor_), text);
  cursor_ += static_cast<int>(text.size());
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

bool Tui::handle(Event event) {
  update();
  if (event == Event::Custom) {
    return true;
  }
  if (event == Event::CtrlX) {
    ctrl_x_ = true;
    return true;
  }
  if (std::exchange(ctrl_x_, false) && event == Event::CtrlC) {
    screen_.Exit();
    return true;
  }
  if (const auto* url = client_.url_elicitation(); url && !client_.permission()) {
    handle_url(event, *url);
    return true;
  }
  if (auto* editor = active_form_editor(); editor && !client_.permission()) {
    handle_form(event, *editor);
    return true;
  }
  if (auth_review_ && !client_.permission()) {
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
  if (!client_.permission() && !tool_browser_ && !help_view_) {
    if (palette_open_) {
      handle_palette(event);
      return true;
    }
    if (event == Event::AltX) {
      palette_query_.clear();
      palette_cursor_ = 0;
      palette_selected_ = 0;
      snippet_files_.reset();
      palette_open_ = true;
      return true;
    }
  }
  int scroll = 0;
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
    }
    return true;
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
