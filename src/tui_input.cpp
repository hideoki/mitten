#include <algorithm>
#include <array>
#include <ftxui/screen/string_internal.hpp>
#include <ftxui/screen/terminal.hpp>
#include <iostream>
#include <utility>

#include "clipboard.hpp"
#include "prompt_file.hpp"
#include "tui_app.hpp"

namespace mitten::tui {

using namespace ftxui;

namespace {

bool is_text_binding(std::string_view action) {
  return action == KILL_LINE_START_BINDING || action == KILL_WORD_BACKWARD_BINDING ||
         action == KILL_WORD_FORWARD_BINDING;
}

std::size_t line_start(std::string_view draft, std::size_t position) {
  if (position == 0) return 0;
  const auto newline = draft.rfind('\n', position - 1);
  return newline == std::string_view::npos ? 0 : newline + 1;
}

bool is_word_glyph(std::string_view text, std::size_t position) {
  std::uint32_t codepoint{};
  if (!EatCodePoint(text, position, &position, &codepoint)) return false;
  const auto property = CodepointToWordBreakProperty(codepoint);
  return property == WordBreakProperty::ALetter || property == WordBreakProperty::Hebrew_Letter ||
         property == WordBreakProperty::Katakana || property == WordBreakProperty::Numeric;
}

std::size_t forward_word_end(std::string_view text, std::size_t position) {
  // Unlike FTXUI's forward motion, a cut must consider the glyph at the cursor first.
  while (position < text.size() && !is_word_glyph(text, position)) position = GlyphNext(text, position);
  while (position < text.size() && is_word_glyph(text, position)) position = GlyphNext(text, position);
  return position;
}

}  // namespace

std::string keybinding_stroke(const Event& event) {
  const auto& input = event.input();
  if (event == Event::TabReverse || input == "\x1b[9;2u" || input == "\x1b[27;2;9~") return "Shift-Tab";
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

void Tui::submit() {
  if (reject_locked_prompt()) return;
  if (send_prompt(active_view(), draft_, active_view().attachments)) {
    active_view().attachments.clear();
    draft_.clear();
    cursor_ = 0;
    active_view().vi.reset();
  }
}

bool Tui::send_prompt(BufferView& view, std::string_view prompt, std::span<const acp::Content> attachments,
                      std::optional<IdleSubmission> idle, std::string* error) {
  const auto& session = *view.snapshot;
  if (session.agent_stopped()) {
    if (error) *error = "the agent is disconnected";
    return false;
  }
  const bool empty_prompt = blank_prompt(prompt);
  if (empty_prompt && attachments.empty()) return false;
  const bool starts_turn = session.state() == State::Ready;
  auto result =
      manager_.submit_prompt(session.target(), empty_prompt ? "" : std::string(prompt), attachments, std::move(idle));
  if (!result) {
    if (error) {
      *error = std::move(result.error());
    } else {
      say(view, std::move(result.error()));
    }
    return false;
  }
  if (!*result) {
    // The session has already reported why it did not send the prompt.
    if (error) *error = "the agent did not accept it";
    return false;
  }
  const auto sent = empty_prompt ? std::string_view{} : prompt;
  view.prompt_history.submitted(sent);
  if (settings_.prompt_history && prompt_archive_) {
    if (const auto saved = prompt_archive_->record(sent); !saved) binding_notice_ = saved.error();
  }
  if (starts_turn) view.transcript.await_prompt();
  view.transcript.follow();
  return true;
}

void Tui::submit_startup_prompt() {
  if (!startup_submission_) return;
  const auto found = views_.find(startup_submission_->handle);
  if (found == views_.end()) {
    // The buffer was closed through the ordinary draft-discard confirmation.
    startup_submission_.reset();
    return;
  }
  auto& view = found->second;
  const auto& session = *view.snapshot;
  const auto session_id = session.session_id();
  if (!session_id.empty() && startup_submission_->session_id.empty()) startup_submission_->session_id = session_id;
  const bool other_session = !session_id.empty() && session_id != startup_submission_->session_id;
  const auto cancel = [&] {
    startup_submission_.reset();
    say(view, "The initial prompt was not sent. It remains in the draft for this session.");
  };
  if (session.state() == State::Failed || session.agent_stopped() || other_session) return cancel();
  if (session_id.empty() || session.state() != State::Ready || !session.can_submit()) return;
  // Wait for the user's discard decision. Keeping the buffer resumes submission, and closing it discards the draft.
  if (close_confirmation_ && close_confirmation_->handle == found->first) return;
  const bool active = found->first == active_handle_;
  auto& draft = active ? draft_ : view.draft;
  auto& cursor = active ? cursor_ : view.cursor;
  // Release the lock first so a repeated Ready publication or a later reconnect can never send it again.
  startup_submission_.reset();
  if (!send_prompt(view, draft, {})) return cancel();
  draft.clear();
  cursor = 0;
  view.vi.reset();
}

bool Tui::reject_locked_prompt() {
  if (!prompt_locked()) return false;
  binding_notice_ = "The initial prompt is sent when the session is ready";
  return true;
}

void Tui::insert_draft(std::string_view text) {
  draft_.insert(static_cast<std::size_t>(cursor_), text);
  cursor_ += static_cast<int>(text.size());
}

void Tui::kill_text(TextInput input, std::size_t begin, std::size_t end) {
  if (begin == end) return;
  (input.private_cut ? *input.private_cut : kill_buffer_) = input.text.substr(begin, end - begin);
  input.text.erase(begin, end - begin);
  input.cursor = static_cast<int>(begin);
}

bool Tui::handle_text_editing(const Event& event, TextInput input) {
  if (event == Event::CtrlA || event == Event::CtrlE || event == Event::CtrlK) {
    const auto position = static_cast<std::size_t>(input.cursor);
    const auto newline = input.text.find('\n', position);
    const auto end = std::min(input.text.size(), newline);
    if (event == Event::CtrlA) {
      input.cursor = static_cast<int>(line_start(input.text, position));
    } else if (event == Event::CtrlE) {
      input.cursor = static_cast<int>(end);
    } else {
      kill_text(input, position, end + (end == position && newline != std::string::npos ? 1 : 0));
    }
    return true;
  }
  if (event == Event::CtrlY) {
    auto text = input.private_cut ? *input.private_cut : kill_buffer_;
    if (!input.multiline) std::ranges::replace_if(text, [](char ch) { return ch == '\r' || ch == '\n'; }, ' ');
    input.text.insert(static_cast<std::size_t>(input.cursor), text);
    input.cursor += static_cast<int>(text.size());
    return true;
  }
  if (event == Event::CtrlB) return input.component->OnEvent(Event::ArrowLeft);
  if (event == Event::CtrlF) return input.component->OnEvent(Event::ArrowRight);
  if (event == Event::AltB) return input.component->OnEvent(Event::ArrowLeftCtrl);
  if (event == Event::AltF) return input.component->OnEvent(Event::ArrowRightCtrl);
  if (event == Event::CtrlH) return input.component->OnEvent(Event::Backspace);
  if (event == Event::CtrlD) return input.component->OnEvent(Event::Delete);
  return false;
}

void Tui::run_text_binding(std::string_view action, TextInput input) {
  const auto position = static_cast<std::size_t>(input.cursor);
  const auto before = input.text.size();
  if (action == KILL_LINE_START_BINDING) {
    kill_text(input, line_start(input.text, position), position);
  } else if (action == KILL_WORD_BACKWARD_BINDING) {
    input.component->OnEvent(Event::ArrowLeftCtrl);
    kill_text(input, static_cast<std::size_t>(input.cursor), position);
  } else if (action == KILL_WORD_FORWARD_BINDING) {
    kill_text(input, position, forward_word_end(input.text, position));
  }
  if (&input.text == &palette_query_ && input.text.size() != before) {
    palette_selected_ = 0;
    if (palette_mode_ == PaletteMode::FileMention) {
      mention_keys_.clear();
      update_mention_matches();
    }
  }
}

void Tui::move_choice(int step) {
  const auto* request = active_session().permission();
  if (request) {
    const int size = static_cast<int>(request->options.size());
    auto& view = active_view();
    const int current = view.permission_choice.value_or(step > 0 ? -1 : size);
    const int choice = std::clamp(current + step, 0, size - 1);
    if (choice != view.permission_choice) {
      view.permission_choice = choice;
      rendered_permission_->choice.reset();
    }
    const auto& option = request->options[choice];
    const auto& frame = *rendered_permission_;
    view.reveal_choice =
        option.kind == "reject_once" || option.kind == "reject_always" || frame.reviewed_subject == frame.subject_end;
  }
}

void Tui::update_config_browser() {
  if (!active_view().config_browser) return;
  const auto state = active_session().state();
  if (state != State::Ready && state != State::SettingConfig && state != State::Running && state != State::Cancelling) {
    active_view().config_browser.reset();
    return;
  }
  auto& browser = *active_view().config_browser;
  const auto& options = active_session().config_options();
  const auto selected =
      browser.selected >= static_cast<int>(browser.options.size())
          ? options.end()
          : std::ranges::find(options, browser.options[browser.selected].id, &acp::ConfigOption::id);
  if (selected == options.end()) {
    const auto completion = static_cast<int>(options.size());
    browser.selected = browser.selected == static_cast<int>(browser.options.size()) || options.empty()
                           ? completion
                           : std::min(browser.selected, completion - 1);
    browser.choice.reset();
  } else {
    if (browser.choice) {
      const auto& value = browser.options[browser.selected].choices[*browser.choice].value;
      const auto choice = std::ranges::find(selected->choices, value, &acp::ConfigChoice::value);
      if (choice != selected->choices.end()) {
        browser.choice = static_cast<int>(choice - selected->choices.begin());
      } else {
        browser.choice.reset();
      }
    }
    browser.selected = static_cast<int>(selected - options.begin());
  }
  browser.options = options;
}

void Tui::handle_config(const Event& event) {
  auto& browser = *active_view().config_browser;
  if (event == Event::CtrlC || (event == Event::Escape && (browser.direct || !browser.choice))) {
    active_view().config_browser.reset();
    return;
  }
  if (event == Event::Escape) {
    browser.choice.reset();
    return;
  }
  if (!active_session().can_set_config()) return;
  if (browser.choice) {
    const auto& option = browser.options[browser.selected];
    const int page = std::max(1, pane_height_ - 1);
    browser.choice = move_selection(event, *browser.choice, static_cast<int>(option.choices.size()), page);
    if (event == Event::Return) {
      report_session_result(
          manager_.set_config(active_session().target(), option.id, option.choices[*browser.choice].value));
      browser.choice.reset();
      browser.direct = false;
    }
    return;
  }
  const int page = form_review_page_size(pane_height_ - 2);
  browser.selected = move_selection(event, browser.selected, static_cast<int>(browser.options.size()) + 1, page);
  if (event == Event::Return) {
    if (browser.selected == static_cast<int>(browser.options.size())) {
      active_view().config_browser.reset();
    } else
      select_config_option(browser.selected);
  }
}

void Tui::select_config_option(int index) {
  auto& browser = *active_view().config_browser;
  browser.selected = index;
  const auto& selected = browser.options[index];
  const auto current = std::ranges::find(selected.choices, selected.current, &acp::ConfigChoice::value);
  browser.choice = current == selected.choices.end() ? 0 : static_cast<int>(current - selected.choices.begin());
}

bool Tui::settings_available() {
  if (active_session().can_set_config()) return true;
  binding_notice_ = active_session().has_pending_config() ? "Wait for the current settings change to finish"
                                                          : "Wait until the agent is ready to change settings";
  return false;
}

void Tui::handle_agent_setting_shortcut(bool cycle_mode) {
  if (!settings_available()) return;
  const auto& options = active_session().config_options();
  const std::string_view category = cycle_mode ? "mode" : "model";
  const auto option =
      std::ranges::find_if(options, [category](const auto& entry) { return entry.category == category; });
  if (option == options.end()) {
    binding_notice_ =
        cycle_mode ? "The agent did not provide a mode selector" : "The agent did not provide a model selector";
    return;
  }
  if (!cycle_mode) {
    active_view().config_browser = ConfigBrowser{.options = options, .direct = true};
    select_config_option(static_cast<int>(option - options.begin()));
    return;
  }
  const auto& choices = option->choices;
  const auto current = std::ranges::find(choices, option->current, &acp::ConfigChoice::value);
  const auto next = current == choices.end() || current + 1 == choices.end() ? choices.begin() : current + 1;
  report_session_result(manager_.set_config(active_session().target(), option->id, next->value));
}

void Tui::handle_tools(const Event& event, int scroll) {
  auto& browser = *active_view().tool_browser;
  if (event == Event::Escape) {
    if (browser.details) {
      browser.details.reset();
    } else {
      active_view().tool_browser.reset();
    }
    return;
  }
  if (event == Event::Character('x')) {
    const auto& target = browser.details ? browser.details : browser.selection;
    if (target &&
        (!browser.background_only ||
         (active_session().background() && std::ranges::contains(*active_session().background(), *target))) &&
        report_session_result(manager_.cancel_activity(active_session().target(), *target))) {
      binding_notice_ = "Stop requested";
    }
    return;
  }
  if (browser.details) {
    browser.top = std::clamp(browser.top + scroll, 0, browser.bottom);
  } else if (event == Event::Return) {
    if (browser.selection && active_view().transcript.tool(*browser.selection)) {
      browser.details = browser.selection;
      browser.top = 0;
    }
  } else {
    const auto tools = tool_choices();
    const auto count = static_cast<int>(tools.size());
    if (!count) return;
    if (browser.selection) {
      const auto selected = std::ranges::find(tools, *browser.selection);
      if (selected != tools.end()) browser.selected = static_cast<int>(selected - tools.begin());
    }
    browser.selected = move_selection(event, browser.selected, count, std::max(1, pane_height_ - 1));
    browser.selection = tools[browser.selected];
  }
}

void Tui::handle_history_search(const Event& event) {
  auto& view = active_view();
  auto& history = view.prompt_history;
  if (event == Event::Escape || event == Event::CtrlG || event == Event::CtrlC) {
    view.prompt_archive_load.reset();
    history.finish_search(false, draft_, cursor_);
  } else if (event == Event::Return || event == Event::Tab) {
    if (view.prompt_archive_load) {
      view.prompt_archive_load->accept = true;
    } else {
      history.finish_search(true, draft_, cursor_);
    }
  } else if (event.is_character() || event == Event::Backspace || event == Event::CtrlH) {
    auto query = std::string(history.search_query());
    if (event.is_character()) {
      query += event.character();
    } else if (!query.empty()) {
      query.resize(GlyphPrevious(query, query.size()));
    }
    history.search_edit(std::move(query), draft_, cursor_);
  }
}

void Tui::clear_prompt_history() {
  if (prompt_archive_) {
    if (!prompt_archive_clear_) {
      const auto queued = prompt_archive_->clear();
      if (!queued) {
        binding_notice_ = queued.error();
        return;
      }
      auto& clear = prompt_archive_clear_.emplace(*queued);
      for (const auto& [handle, view] : views_) clear.counts.emplace_back(handle, view.prompt_history.size());
    }
    binding_notice_ = "Clearing prompt history…";
    return;
  }
  for (auto& [handle, view] : views_) {
    const bool active = handle == active_handle_;
    view.prompt_history.clear(active ? draft_ : view.draft, active ? cursor_ : view.cursor);
  }
  binding_notice_ = "Prompt history cleared";
}

void Tui::poll_prompt_archive() {
  if (!prompt_archive_) return;
  std::string error;
  for (auto& reply : prompt_archive_->take_replies()) {
    using Action = PromptArchiveWorker::Action;
    if (reply.action == Action::Load) {
      const auto found = std::ranges::find_if(views_, [&](const auto& pair) {
        return pair.second.prompt_archive_load && pair.second.prompt_archive_load->id == reply.id;
      });
      if (found == views_.end()) continue;
      auto& view = found->second;
      const auto request = *std::exchange(view.prompt_archive_load, {});
      auto& history = view.prompt_history;
      if (!history.searching()) continue;
      const bool active = found->first == active_handle_;
      auto& draft = active ? draft_ : view.draft;
      auto& cursor = active ? cursor_ : view.cursor;
      if (!reply.entries) error = std::move(reply.entries.error());
      auto entries = reply.entries ? std::move(*reply.entries) : std::vector<std::string>{};
      if (history.finish_archive_load(std::move(entries), request.repeats, draft, cursor)) {
        if (request.accept) history.finish_search(true, draft, cursor);
      } else if (active && reply.entries) {
        binding_notice_ = "No sent prompts to search";
      }
    } else if (reply.action == Action::Clear && prompt_archive_clear_ && reply.id == prompt_archive_clear_->id) {
      auto clear = std::move(*std::exchange(prompt_archive_clear_, {}));
      if (!reply.entries) {
        error = std::move(reply.entries.error());
        continue;
      }
      for (const auto& [handle, count] : clear.counts) {
        const auto found = views_.find(handle);
        if (found == views_.end()) continue;
        auto& view = found->second;
        const bool active = handle == active_handle_;
        const bool newer_search = view.prompt_archive_load && view.prompt_archive_load->id > clear.id;
        view.prompt_history.clear_prefix(count, active ? draft_ : view.draft, active ? cursor_ : view.cursor,
                                         newer_search);
        if (!newer_search) view.prompt_archive_load.reset();
      }
      binding_notice_ = "Prompt history cleared";
    } else if (!reply.entries) {
      error = std::move(reply.entries.error());
    }
  }
  if (!error.empty()) binding_notice_ = std::move(error);
}

void Tui::handle_attachments(const Event& event) {
  auto& view = active_view();
  if (event == Event::Escape || event == Event::CtrlC) {
    view.attachment_selection.reset();
    return;
  }
  if (view.attachments.empty()) return;
  auto& selected = *view.attachment_selection;
  if (event == Event::Delete || event == Event::Character('d')) {
    view.attachments.erase(view.attachments.begin() + selected);
  }
  selected = move_selection(event, selected, std::max(1, static_cast<int>(view.attachments.size())),
                            std::max(1, pane_height_ - 1));
}

void Tui::run_prompt_binding(std::string_view action) {
  auto& transcript = active_view().transcript;
  if (action == TRANSCRIPT_PAGE_UP_BINDING || action == TRANSCRIPT_PAGE_DOWN_BINDING) {
    const int page = std::max(1, transcript.viewport_height() - 1);
    transcript.scroll(action == TRANSCRIPT_PAGE_UP_BINDING ? -page : page);
  } else if (action == HISTORY_SEARCH_BINDING) {
    if (transcript.searching()) {
      transcript.repeat_search(false);
    } else {
      auto& view = active_view();
      auto& history = view.prompt_history;
      if (view.prompt_archive_load) {
        ++view.prompt_archive_load->repeats;
        return;
      }
      if (!history.searching() && settings_.prompt_history && prompt_archive_) {
        const auto queued = prompt_archive_->load();
        if (queued) {
          view.prompt_archive_load.emplace(*queued);
          history.begin_archive_search(draft_, cursor_);
          return;
        }
        binding_notice_ = queued.error();
      }
      if (!history.search_previous(draft_, cursor_) && binding_notice_.empty()) {
        binding_notice_ = "No sent prompts to search";
      }
    }
  } else if (action == CATALOG_SEARCH_BINDING || action == TRANSCRIPT_REVERSE_SEARCH_BINDING) {
    const bool forward = action == CATALOG_SEARCH_BINDING;
    if (transcript.searching()) {
      transcript.repeat_search(forward);
    } else if (!transcript.start_search(forward)) {
      binding_notice_ = "No transcript to search";
    }
  } else if (action == SELECT_MODEL_BINDING) {
    handle_agent_setting_shortcut(false);
  }
}

Tui::ViewContext Tui::view_context() {
  auto& view = active_view();
  const auto& session = *view.snapshot;
  auto* interaction = interaction_view();
  const auto* permission = session_browser_ ? nullptr : session.permission();
  const auto* url = interaction ? interaction->url() : nullptr;
  auto* editor = form_editor(interaction);
  ViewContext context{
      .session = &session,
      .interaction = interaction,
      .permission = permission,
      .url = url,
      .editor = editor,
      .layers =
          {
              .quit_confirmation = quit_confirmation_,
              .restart_confirmation = restart_confirmation_.has_value(),
              .close_confirmation = close_confirmation_.has_value(),
              .title_editor = title_editor_.has_value(),
              .buffer_picker_open = buffer_picker_.has_value(),
              .buffer_picker_visible = showing_buffer_picker(),
              .permission = permission != nullptr,
              .url = url != nullptr,
              .form = editor != nullptr,
              .auth_review = interaction && interaction->auth_review,
              .sessions = session_browser_.has_value(),
              .closing = session.state() == State::ClosingSession,
              .config = view.config_browser.has_value() && session.state() != State::AuthenticationRequired &&
                        session.state() != State::Authenticating,
              .tools = view.tool_browser.has_value(),
              .links = view.link_browser.has_value(),
              .attachments = view.attachment_selection.has_value(),
              .information = information_view_.has_value(),
              .debug = information_view_ && information_view_->kind == InformationView::Kind::Debug,
              .session_intro = showing_session_intro(),
              .agent_stopped = session.agent_stopped(),
              .elicitation = session.elicitation() != nullptr,
              .transcript_searching = view.transcript.searching(),
              .history_searching = view.prompt_history.searching(),
              .selecting_details = view.transcript.selecting_details(),
              .palette_open = palette_open_,
              .palette_mode = palette_mode_,
          },
      .catalog_search = catalog_search_available(),
      .text_input = std::nullopt,
  };
  const auto& layers = context.layers;
  const auto target = layers.input_target();
  if (title_editor_) {
    context.text_input.emplace(title_editor_->text, title_editor_->cursor, title_editor_->input);
  } else if (const auto field = target == ViewSurface::Form ? editor->text_field() : std::nullopt) {
    context.text_input.emplace(field->text, field->cursor, field->input, field->multiline, field->private_cut);
  } else if (context.catalog_search && catalog_filter_->search) {
    auto& search = *catalog_filter_->search;
    context.text_input.emplace(search.text, search.cursor, search.input);
  } else if (target == ViewSurface::Palette) {
    context.text_input.emplace(palette_query_, palette_cursor_, palette_input_);
  } else if (layers.prompt() && !layers.searching() && !prompt_locked()) {
    context.text_input.emplace(draft_, cursor_, input_, true);
  }
  return context;
}

bool Tui::transcript_paging_available(const ViewLayers& layers) const {
  const auto pane = layers.pane();
  return layers.transcript_pane() || (pane == ViewSurface::Information && transcript_above_information_) ||
         (layers.below_transcript(pane) && (pane != ViewSurface::Permission || !active_view().permission_details));
}

bool Tui::keybinding_available(const NamedValues::value_type& binding, const ViewContext& context) const {
  const auto& [sequence, command] = binding;
  const auto& layers = context.layers;
  if (layers.quit_confirmation) return command == ESCAPE_BINDING || command == REDRAW_BINDING;
  if (const auto* local = find_local_command(LocalCommandQuery(command).name)) {
    using enum LocalCommandBinding;
    switch (local->binding) {
      case Local:
        return layers.local_allowed();
      case Always:
        if (local->id == LocalCommandId::SwitchSession && sequence == SESSION_SWITCH_SEQUENCE) {
          const auto pane = layers.pane();
          return layers.transcript_pane() || layers.below_transcript(pane) || pane == ViewSurface::SessionIntro;
        }
        return true;
      case BufferPicker:
        return layers.local_allowed() || (sequence != SESSION_CLOSE_SEQUENCE && context.catalog_search &&
                                          !catalog_filter_->search && highlighted_buffer());
      case Display:
        return layers.display_allowed(sequence);
      case Prompt:
        return layers.prompt() && !layers.history_searching;
      case TurnCancel:
        if (sequence == TURN_CANCEL_SEQUENCE) {
          return (layers.local_allowed() || context.session->permission()) && context.session->can_cancel();
        }
        return layers.local_allowed();
    }
  }
  if (command == REDRAW_BINDING) return true;
  if (command == CATALOG_SEARCH_BINDING) {
    return context.catalog_search || layers.local_allowed() || layers.transcript_search();
  }
  if (command == TRANSCRIPT_REVERSE_SEARCH_BINDING) {
    return layers.local_allowed() || layers.transcript_search();
  }
  if (command == CATALOG_DELETE_BINDING) {
    if (!context.catalog_search || catalog_filter_->search) return false;
    const auto choices = buffer_choices();
    return !choices.empty() && can_delete_choice(choices[selected_buffer_choice(choices)]);
  }
  if (command == TRANSCRIPT_PAGE_UP_BINDING || command == TRANSCRIPT_PAGE_DOWN_BINDING) {
    return transcript_paging_available(layers) &&
           !(layers.input_target() == ViewSurface::Form && sequence.starts_with("Shift-Tab"));
  }
  if (is_text_binding(command)) return context.text_input.has_value();
  if (command == HISTORY_SEARCH_BINDING) return layers.prompt() && (!prompt_locked() || layers.transcript_search());
  if (command == SELECT_MODEL_BINDING) return layers.prompt() && !layers.history_searching;
  return command == ESCAPE_BINDING && layers.escape_allowed();
}

void Tui::clear_pending_key() {
  pending_key_.clear();
  prefix_hint_at_.store({});
}

bool Tui::handle_keybinding(Event& event, const ViewContext& context) {
  if (event.is_mouse() || event.is_cursor_position() || event.is_cursor_shape()) return false;
  const auto stroke = keybinding_stroke(event);
  const auto first = std::move(pending_key_);
  clear_pending_key();
  const auto sequence = first.empty() ? stroke : first + " " + stroke;
  const auto binding = keybindings_.find(sequence);
  if (binding != keybindings_.end() && binding->second == REDRAW_BINDING) {
    std::cout << "\033[0m\033[2J\033[H";
    return true;
  }
  if (!stroke.empty() || event.is_character() || event == Event::Escape) binding_notice_.clear();
  if (binding != keybindings_.end() && keybinding_available(*binding, context)) {
    if (binding->second == ESCAPE_BINDING) {
      event = Event::Escape;
      return false;
    }
    const LocalCommandQuery query(binding->second);
    const auto* command = find_local_command(query.name);
    if (is_text_binding(binding->second)) {
      run_text_binding(binding->second, *context.text_input);
    } else if ((binding->second == CATALOG_SEARCH_BINDING && context.catalog_search) ||
               binding->second == CATALOG_DELETE_BINDING) {
      run_catalog_binding(binding->second);
    } else if (!command) {
      run_prompt_binding(binding->second);
    } else if (command->accepts_argument() && query.argument.empty()) {
      open_palette(binding->second + " ");
    } else {
      run_local_command(command->id, query.argument);
    }
    return true;
  }
  if (!first.empty()) {
    const auto binding = keybindings_.find(stroke);
    const bool escape = binding != keybindings_.end() && binding->second == ESCAPE_BINDING;
    if (!escape && event != Event::Escape && event != Event::CtrlG && event != Event::CtrlC) {
      binding_notice_ = "Unbound key sequence " + (stroke.empty() ? first : sequence);
    }
    return true;
  }
  if (stroke.empty()) return false;
  const auto prefix = stroke + " ";
  for (auto binding = keybindings_.lower_bound(prefix);
       binding != keybindings_.end() && binding->first.starts_with(prefix); ++binding) {
    if (keybinding_available(*binding, context)) {
      pending_key_ = stroke;
      if (stroke == "C-x" || stroke == TURN_CANCEL_PREFIX) {
        prefix_hint_at_ = std::chrono::steady_clock::now() + PREFIX_HINT_DELAY;
      }
      return true;
    }
  }
  return false;
}

void Tui::copy_transcript_text(std::string_view text, std::string_view copied) {
  if (clipboard_.busy()) {
    binding_notice_ = "Clipboard command is still running";
    return;
  }
  clipboard_.try_start(
      [command = settings_.clipboard_command, text = std::string(text), copied = std::string(copied)](
          std::stop_token stop) mutable {
        auto result = copy_to_clipboard(std::move(command), text, stop);
        return result ? std::move(copied) : std::move(result.error());
      });
}

void Tui::poll_clipboard() {
  if (auto result = clipboard_.take_result()) binding_notice_ = std::move(*result);
}

bool Tui::is_shift_enter(const Event& event) {
  return event.input() == "\x1b[13;2u" || event.input() == "\x1b[27;2;13~";
}

bool Tui::handle(Event event) {
  const auto drawn = active_view().snapshot;
  const auto* drawn_view = interaction_view();
  const auto drawn_interaction = drawn_view ? drawn_view->snapshot : nullptr;
  const auto drawn_question = drawn_view ? drawn_view->question_sequence() : std::nullopt;
  const auto drawn_permission = session_browser_ ? std::nullopt : drawn->permission_sequence();
  update();
  if (event == Event::Custom) return false;
  if (quit_confirmation_) {
    if (handle_keybinding(event, view_context())) return true;
    if (event == Event::Character('y')) {
      screen_.Exit();
    } else if (event == Event::Character('n') || event == Event::Escape) {
      quit_confirmation_ = false;
    }
    return true;
  }
  if (drawn->target().handle != active_session().target().handle) return true;
  if (handle_vi_search_result(event)) return true;
  const auto before_replay = view_context();
  const auto* next = before_replay.interaction ? before_replay.interaction->snapshot.get() : nullptr;
  const auto next_permission = before_replay.layers.sessions ? std::nullopt : active_session().permission_sequence();
  const auto next_question = before_replay.interaction ? before_replay.interaction->question_sequence() : std::nullopt;
  if (drawn_permission != next_permission || drawn_question != next_question ||
      ((drawn_permission || drawn_question) &&
       (!drawn_interaction || !next || drawn_interaction->target() != next->target())))
    return true;
  const auto& input = event.input();
  const bool shift_enter = is_shift_enter(event);
  const bool newline = event == Event::CtrlJ || shift_enter || input == "\x1b[106;5u";
  // Keep the original Return stroke for custom two-key sequences.
  if (event == Event::CtrlM || input == "\x1b[13u" || input == "\x1b[13;1u") event = Event::Return;
  const bool replayed =
      !before_replay.layers.input_modal() && !before_replay.layers.agent_stopped && replay_mention_keys();
  const auto context = replayed ? view_context() : before_replay;
  const auto& layers = context.layers;
  auto& transcript = active_view().transcript;
  const auto target = layers.input_target();
  const bool modal = layers.input_modal();
  const bool page_transcript = transcript_paging_available(layers);
  using enum ViewSurface;
  int scroll = 0;
  if (handle_vi(event, context, newline, scroll)) return true;
  if (layers.local_allowed()) {
    if (keybinding_stroke(event) == "M-w" && pending_key_.empty()) {
      if (const auto text = transcript.selected_text()) copy_transcript_text(*text);
      else binding_notice_ = "Select transcript text with the mouse first";
      return false;
    }
    if (transcript.has_text_selection() && (event == Event::CtrlG || event == Event::Escape)) {
      transcript.clear_text_selection();
      return true;
    }
  }
  const bool leave_settings = target == Config && event == Event::CtrlG;
  if (modal || !event.is_mouse()) transcript.clear_text_selection();
  if (handle_keybinding(event, context)) return true;
  // The escape binding translates C-g before the settings handler sees it.
  if (leave_settings && event == Event::Escape) {
    handle_config(Event::CtrlC);
    return true;
  }
  const int page = std::max(1, (modal ? pane_height_ : transcript.viewport_height()) - 1);
  if (event == Event::PageUp) scroll = -page;
  if (event == Event::PageDown) scroll = page;
  if (!page_transcript && (target == Information || target == Debug || target == Tools || target == Permission)) {
    if (event == Event::Special("\x1bp")) scroll = -page;
    if (event == Event::AltV || event == Event::CtrlV) scroll = page;
  }
  if (event.is_mouse() && event.mouse().button == Mouse::WheelUp) scroll = -3;
  if (event.is_mouse() && event.mouse().button == Mouse::WheelDown) scroll = 3;
  const bool interaction = layers.below_transcript(target);
  if (page_transcript) {
    if (event == Event::Special("\x1b>")) {
      transcript.follow();
      return true;
    }
    if (layers.transcript_pane() && !layers.palette_visible() && (event == Event::PageUp || event == Event::PageDown)) {
      const int transcript_page = std::max(1, transcript.viewport_height() - 1);
      transcript.scroll(event == Event::PageUp ? -transcript_page : transcript_page);
      return true;
    }
  }
  if (interaction && interaction_box_.x_max >= 0 && !(target == Permission && active_view().permission_details)) {
    if (event.is_mouse() && event.mouse().y < interaction_box_.y_min) {
      const auto& mouse = event.mouse();
      if (scroll) {
        transcript.scroll(scroll);
        return true;
      }
      // A click on a transcript heading toggles it without moving focus away from the interaction.
      if (mouse.button == Mouse::Left && !mouse.shift && !mouse.meta && !mouse.control) {
        if (mouse.motion == Mouse::Released) transcript.toggle_details_at(mouse.x, mouse.y);
        return true;
      }
    }
  }
  if (target == Debug) {
    handle_information(event, scroll);
    return true;
  }
  if (target == BufferControls && !active_handle_ && showing_buffer_picker() && !title_editor_ &&
      event == Event::AltX) {
    buffer_picker_.reset();
    dismiss_catalog();
    open_palette();
    return true;
  }
  if (target == BufferControls) return handle_buffers(event);
  if (target == TranscriptSearch) {
    if (event == Event::Escape || event == Event::CtrlG || event == Event::CtrlC) {
      transcript.finish_search(false);
    } else if (event == Event::Return) {
      transcript.finish_search(true);
    } else if (event.is_character() || event == Event::Backspace || event == Event::CtrlH) {
      auto query = std::string(transcript.search_query());
      if (event.is_character()) {
        query += event.character();
      } else if (!query.empty()) {
        query.resize(GlyphPrevious(query, query.size()));
      }
      transcript.edit_search(std::move(query));
    }
    return true;
  }
  if (layers.recovery_palette()) {
    handle_palette(event);
    return true;
  }
  if (event == Event::AltX && layers.open_recovery()) {
    open_palette({}, PaletteMode::Recovery);
    return true;
  }
  if (event == Event::AltX && layers.stopped_input()) {
    open_palette();
    return true;
  }
  if (target == Palette && layers.stopped_input()) {
    handle_palette(event);
    return true;
  }
  if (newline) {
    if (layers.prompt() && !layers.searching() && !reject_locked_prompt()) {
      insert_draft("\n");
    } else if (const auto field = target == Form ? context.editor->text_field() : std::nullopt;
               field && field->multiline) {
      field->text.insert(static_cast<std::size_t>(field->cursor), "\n");
      ++field->cursor;
    }
    return true;
  }
  if (target == Url || (target == Form && context.editor->inline_fields())) {
    const auto [width, height] = terminal_size_();
    const auto& question = rendered_question_;
    if (!question || question->target != context.interaction->snapshot->target() ||
        context.interaction->question_sequence() != question->sequence || question->width != width ||
        question->height != height)
      return true;
  }
  switch (target) {
    case HistorySearch:
      handle_history_search(event);
      return true;
    case Url:
      handle_url(event, *context.url, scroll);
      return true;
    case Form:
      handle_form(event, *context.editor, scroll);
      return true;
    case AuthReview:
      handle_auth_review(event);
      return true;
    case Sessions:
      handle_sessions(event);
      return true;
    case Closing:
      return true;
    case Config:
      if (event == Event::Return && drawn->revision() != active_session().revision()) return true;
      handle_config(event);
      return true;
    case Links:
      handle_links(event);
      return true;
    case Attachments:
      handle_attachments(event);
      return true;
    case Palette:
      handle_palette(event);
      return true;
    default:
      break;
  }
  if (!modal) {
    if (event == Event::AltX) {
      open_palette();
      return true;
    }
    if (event.is_mouse()) {
      const auto& mouse = event.mouse();
      if (mouse.button == Mouse::Left && !mouse.shift && !mouse.meta && !mouse.control)
        return transcript.select_text(mouse);
    }
  }
  if (target == Information) {
    handle_information(event, scroll);
    return true;
  }
  if (event == Event::CtrlG || event == Event::CtrlC) return true;

  if (target == Permission) {
    const auto& session = *context.session;
    auto& view = active_view();
    const auto [width, height] = terminal_size_();
    const bool request_rendered = rendered_permission_ && rendered_permission_->target == session.target() &&
                                  rendered_permission_->sequence == session.permission_sequence() &&
                                  rendered_permission_->width == width && rendered_permission_->height == height;
    if (event == Event::Escape) {
      if (session.protocol_version() == 2) {
        if (!request_rendered) return true;
        choose_permission(std::nullopt);
      }
      view.permission_choice.reset();
      view.reveal_choice = false;
      if (rendered_permission_) rendered_permission_->choice.reset();
      return true;
    }
    if (event == Event::Character('d')) {
      view.permission_details = !view.permission_details;
      view.permission_top = 0;
      view.reveal_choice = false;
      rendered_permission_.reset();
      return true;
    }
    if (!request_rendered) return true;
    if (scroll != 0) {
      view.permission_top = std::clamp(view.permission_top + scroll, 0, view.permission_bottom);
      return true;
    }
    if (event == Event::ArrowUp || event == Event::CtrlP) move_choice(-1);
    if (event == Event::ArrowDown || event == Event::CtrlN || event == Event::Tab) move_choice(1);
    // FTXUI dispatches a batch of events before drawing the resulting selection and viewport.
    const auto& rendered = *rendered_permission_;
    if (event == Event::Return && rendered.confirmable && rendered.choice && rendered.choice == view.permission_choice &&
        rendered.top == view.permission_top) {
      choose_permission(static_cast<std::size_t>(*rendered.choice));
      view.permission_choice.reset();
      view.permission_top = 0;
    }
    return true;
  }
  if (target == Tools) {
    handle_tools(event, scroll);
    return true;
  }
  if (scroll != 0) {
    active_view().transcript.scroll(scroll);
    return true;
  }

  if (layers.selecting_details) {
    if (event == Event::Home)
      active_view().transcript.move_details(-static_cast<int>(transcript.content().entries().size()));
    if (event == Event::End)
      active_view().transcript.move_details(static_cast<int>(transcript.content().entries().size()));
    if (event == Event::ArrowUp || event == Event::CtrlP) active_view().transcript.move_details(-1);
    if (event == Event::ArrowDown || event == Event::CtrlN) active_view().transcript.move_details(1);
    if (event == Event::Return || event == Event::Character(' ')) active_view().transcript.toggle_selected_details();
    if (event == Event::Escape) active_view().transcript.leave_details();
    return true;
  }
  // Every remaining event edits, completes, or submits the draft.
  if (reject_locked_prompt()) return true;
  if (event == Event::Character('?') && draft_.empty()) {
    run_local_command(LocalCommandId::Help, {});
    return true;
  }
  if (event == Event::Character('@') && active_session().can_submit() &&
      (cursor_ == 0 || std::string_view(" \t\r\n").contains(draft_[cursor_ - 1]))) {
    open_palette({}, PaletteMode::FileMention);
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
    insert_draft("\n");
    return true;
  }
  if (event == Event::CtrlP) return active_view().prompt_history.previous(draft_, cursor_) || input_->OnEvent(Event::ArrowUp);
  if (event == Event::CtrlN) return active_view().prompt_history.next(draft_, cursor_) || input_->OnEvent(Event::ArrowDown);
  return handle_text_editing(event, {draft_, cursor_, input_, true});
}

}  // namespace mitten::tui
