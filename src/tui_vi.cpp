// Vi mode input: Normal and Visual modes at the prompt, vi navigation in the other views, and their rendering. The
// draft commands themselves live in vi_prompt.cpp.
#include <algorithm>
#include <array>
#include <format>
#include <ftxui/dom/node_decorator.hpp>
#include <ftxui/screen/string_internal.hpp>
#include <utility>

#include "tui_app.hpp"

namespace mitten::tui {

using namespace ftxui;

namespace {

// Larger than any view, and small enough to add to a scroll position.
constexpr int WHOLE_VIEW = 1 << 24;

class CursorShapeElement : public NodeDecorator {
public:
  CursorShapeElement(Element child, Screen::Cursor::Shape shape) : NodeDecorator(std::move(child)), shape_(shape) {}

  void ComputeRequirement() override {
    NodeDecorator::ComputeRequirement();
    if (requirement_.focused.enabled) requirement_.focused.cursor_shape = shape_;
  }

private:
  Screen::Cursor::Shape shape_;
};

// The glyph that a prompt key stands for in Normal mode, or an empty string for a key with no vi meaning.
std::string vi_glyph(const Event& event) {
  if (event.is_character()) return event.character();
  static const std::array keys{
      std::pair{Event::ArrowLeft, "h"},      std::pair{Event::Backspace, "h"}, std::pair{Event::CtrlH, "h"},
      std::pair{Event::ArrowDown, "j"},      std::pair{Event::ArrowUp, "k"},   std::pair{Event::ArrowRight, "l"},
      std::pair{Event::Home, "0"},           std::pair{Event::End, "$"},       std::pair{Event::Delete, "x"},
      std::pair{Event::Insert, "i"},         std::pair{Event::CtrlR, "\x12"},  std::pair{Event::ArrowLeftCtrl, "b"},
      std::pair{Event::ArrowRightCtrl, "w"},
  };
  const auto found = std::ranges::find(keys, event, &std::pair<Event, const char*>::first);
  return found == keys.end() ? "" : found->second;
}

// Bindings that edit text or scroll by Emacs habit. Normal mode gives these keys to vi or ignores them.
bool is_emacs_editing(const Event& event) {
  static const std::array keys{Event::CtrlA, Event::CtrlB, Event::CtrlD, Event::CtrlE, Event::CtrlF,
                               Event::CtrlH, Event::CtrlK, Event::CtrlO, Event::CtrlR, Event::CtrlU,
                               Event::CtrlW, Event::CtrlY, Event::AltB,  Event::AltD,  Event::AltF};
  return std::ranges::contains(keys, event);
}

}  // namespace

ViPrompt::Draft Tui::vi_draft() { return {draft_, cursor_, kill_buffer_}; }

std::string Tui::vi_mode_label() const {
  if (!settings_.vi_mode) return {};
  const auto& vi = active_view().vi;
  const auto name = [&]() -> std::string {
    using enum ViPrompt::Mode;
    switch (vi.mode()) {
      case Insert:
        return "INSERT";
      case Normal:
        return "NORMAL";
      case Visual:
        return "VISUAL";
      case VisualLine:
        return "V-LINE";
    }
    std::unreachable();
  }();
  const auto pending = vi.pending();
  return pending.empty() ? name : name + " " + display_text(pending, false);
}

bool Tui::handle_event(Event event) {
  if (!settings_.vi_mode) return handle(std::move(event));
  // Two quick Escapes arrive as one event.
  if (event.input() == "\x1b\x1b") event = Event::Escape;
  if (is_quick_escape(event)) {
    const auto key = Event::Character(event.input().back());
    handle_event(Event::Escape);
    return handle_event(key);
  }
  vi_command_line_requested_ = false;
  const bool handled = handle(std::move(event));
  if (vi_command_line_requested_ && palette_open_) palette_command_line_ = true;
  active_view().vi.normalize(draft_, cursor_);
  return handled;
}

bool Tui::is_quick_escape(const Event& event) {
  const auto& input = event.input();
  if (input.size() != 2 || input.front() != '\x1b' || input.back() <= ' ' || input.back() >= '\x7f' ||
      input.back() == '>' || keybindings_.contains("M-" + input.substr(1)))
    return false;
  const auto target = view_context().layers.input_target();
  if (target == ViewSurface::Prompt) return !active_view().vi.inserting() || !is_emacs_editing(event);
  // Escape can answer an agent request, so a stray Meta key must not stand for it there.
  return (target == ViewSurface::Palette || target == ViewSurface::TranscriptSearch) && !is_emacs_editing(event);
}

bool Tui::vi_overridden(const Event& event) const {
  static const auto DEFAULTS = default_keybindings();
  const auto stroke = keybinding_stroke(event);
  if (stroke.size() < 2) return false;
  const auto bound = keybindings_.find(stroke);
  const auto original = DEFAULTS.find(stroke);
  if (bound != keybindings_.end()) return original == DEFAULTS.end() || original->second != bound->second;
  const auto prefix = stroke + " ";
  const auto chord = keybindings_.lower_bound(prefix);
  return chord != keybindings_.end() && chord->first.starts_with(prefix);
}

bool Tui::handle_vi_search_result(const Event& event) {
  if (!vi_search_result_ || event.is_mouse()) return false;
  auto& transcript = active_view().transcript;
  if (!transcript.searching()) {
    vi_search_result_ = false;
    return false;
  }
  if (!view_context().layers.transcript_search()) return false;
  const bool same = event == Event::Character('n');
  if (same || event == Event::Character('N')) {
    transcript.repeat_search(same == vi_search_forward_);
    return true;
  }
  // Any other key keeps the position and then acts as usual.
  transcript.finish_search(true);
  vi_search_result_ = false;
  return event == Event::Escape;
}

void Tui::repeat_vi_search(bool same_direction) {
  auto& transcript = active_view().transcript;
  if (vi_search_query_.empty()) {
    binding_notice_ = "No previous search";
  } else if (transcript.resume_search(same_direction == vi_search_forward_, vi_search_query_)) {
    vi_search_result_ = true;
  } else {
    binding_notice_ = "No transcript to search";
  }
}

void Tui::run_vi_action(ViAction action) {
  using enum ViAction;
  auto& transcript = active_view().transcript;
  switch (action) {
    case SearchForward:
    case SearchBackward:
      if (!transcript.start_search(action == SearchForward)) binding_notice_ = "No transcript to search";
      break;
    case SearchNext:
    case SearchPrevious:
      repeat_vi_search(action == SearchNext);
      break;
    case HistoryOlder:
      active_view().prompt_history.previous(draft_, cursor_);
      break;
    case HistoryNewer:
      active_view().prompt_history.next(draft_, cursor_);
      break;
    case FirstPage:
      transcript.scroll(-WHOLE_VIEW);
      break;
    case LastPage:
      transcript.follow();
      break;
    case Links:
      run_local_command(LocalCommandId::Links, {});
      break;
    case ToggleDetails:
      run_local_command(LocalCommandId::ToggleDetails, {});
      break;
    case ExpandDetails:
      run_local_command(LocalCommandId::ExpandAllDetails, {});
      break;
    case CollapseDetails:
      run_local_command(LocalCommandId::CollapseAllDetails, {});
      break;
    case Quit:
      run_local_command(LocalCommandId::Quit, {});
      break;
    case CommandLine:
    case None:
      break;
  }
}

bool Tui::handle_vi(Event& event, const ViewContext& context, bool newline, int& scroll) {
  if (!settings_.vi_mode || !pending_key_.empty() || event.is_mouse() || event.is_cursor_position() ||
      event.is_cursor_shape())
    return false;
  const auto& layers = context.layers;
  const auto target = layers.input_target();
  auto& transcript = active_view().transcript;
  const bool erase = event == Event::Backspace || event == Event::CtrlH;

  if (target == ViewSurface::Palette) {
    // As on Vim's command line, erasing the colon or running nothing leaves it.
    if (!palette_command_line_ || !palette_query_.empty() || (!erase && event != Event::Return)) return false;
    close_palette();
    return true;
  }
  if (target == ViewSurface::TranscriptSearch) {
    if (active_view().vi.inserting()) return false;
    if (erase && transcript.search_query().empty()) {
      transcript.finish_search(false);
      return true;
    }
    if (event != Event::Return) return false;
    // An empty query repeats the previous one.
    if (transcript.search_query().empty()) transcript.edit_search(vi_search_query_);
    if (transcript.search_query().empty()) return false;
    vi_search_query_ = transcript.search_query();
    vi_search_forward_ = transcript.searching_forward();
    vi_search_result_ = true;
    return true;
  }
  if (target == ViewSurface::Prompt && !layers.selecting_details) return handle_vi_prompt(event, newline);
  if (target == ViewSurface::HistorySearch || context.text_input) return false;
  return handle_vi_view(event, context, scroll);
}

bool Tui::handle_vi_prompt(Event& event, bool newline) {
  auto& vi = active_view().vi;
  auto& transcript = active_view().transcript;
  if (event == Event::Escape) {
    binding_notice_.clear();
    transcript.clear_text_selection();
    vi.escape(vi_draft());
    return true;
  }
  if (vi.inserting() || vi_overridden(event)) return false;

  const bool incomplete = !vi.pending().empty();
  auto glyph = vi_glyph(event);
  if (newline) glyph = "j";
  // Enter sends the prompt, unless it completes a command or moves a selection.
  if (event == Event::Return && !newline && (incomplete || vi.visual())) glyph = "\n";
  if (!glyph.empty()) {
    binding_notice_.clear();
    if (prompt_locked() && (incomplete || !std::string_view(":/?").contains(glyph))) return reject_locked_prompt();
    const auto action = vi.key(glyph, vi_draft());
    if (auto text = vi.take_clipboard()) copy_transcript_text(*text, "Copied to the clipboard");
    if (action == ViAction::CommandLine) {
      // Continue as M-x, which opens the palette that fits the current session state.
      vi_command_line_requested_ = true;
      event = Event::AltX;
      return false;
    }
    run_vi_action(action);
    return true;
  }

  if (incomplete) vi.escape(vi_draft());
  const int page = std::max(1, transcript.viewport_height() - 1);
  const int half = std::max(1, transcript.viewport_height() / 2);
  const std::array scrolls{std::pair{Event::CtrlB, -page}, std::pair{Event::CtrlF, page},
                           std::pair{Event::CtrlU, -half}, std::pair{Event::CtrlD, half},
                           std::pair{Event::CtrlY, -1},    std::pair{Event::CtrlE, 1}};
  if (const auto found = std::ranges::find(scrolls, event, &std::pair<Event, int>::first); found != scrolls.end()) {
    binding_notice_.clear();
    transcript.scroll(found->second);
    return true;
  }
  return is_emacs_editing(event);
}

bool Tui::handle_vi_view(Event& event, const ViewContext& context, int& scroll) {
  using enum ViewSurface;
  const auto& layers = context.layers;
  const auto target = layers.input_target();
  const char prefix = std::exchange(vi_view_prefix_, 0);
  if (vi_overridden(event)) return false;

  const bool selecting = target == Prompt;
  const bool picker = target == BufferControls && layers.buffer_picker_visible && !layers.restart_confirmation &&
                      !layers.close_confirmation;
  const bool reviewing = layers.restart_confirmation || layers.close_confirmation || target == AuthReview ||
                         (session_browser_ && session_browser_->confirm_delete);
  const bool details = target == Tools && active_view().tool_browser->details;
  const bool inline_form = target == Form && context.editor->inline_fields();
  // These views scroll by rows. The others move a selection.
  const bool scrolls = details || target == Permission || target == Url || inline_form;
  const auto move = [&](int rows, const Event& selection) {
    if (scrolls) scroll = rows;
    event = scrolls ? Event::Special("") : selection;
  };
  const int half = std::max(1, pane_height_ / 2);

  const auto& input = event.input();
  const char key = event.is_character() && input.size() == 1 ? input.front() : 0;
  if (prefix == 'g') {
    if (key == 'g') move(-WHOLE_VIEW, Event::Home);
    return key != 'g';
  }
  if (prefix == 'z') {
    if (key == 'a' || key == 'o' || key == 'c') event = Event::Return;
    if (key == 'R') run_vi_action(ViAction::ExpandDetails);
    if (key == 'M') run_vi_action(ViAction::CollapseDetails);
    return event != Event::Return;
  }
  const bool rows_only = details || target == Url;
  switch (key) {
    case 'j':
      if (rows_only)
        move(1, event);
      else
        event = Event::ArrowDown;
      return false;
    case 'k':
      if (rows_only)
        move(-1, event);
      else
        event = Event::ArrowUp;
      return false;
    case 'G':
      move(WHOLE_VIEW, Event::End);
      return false;
    case 'g':
      vi_view_prefix_ = key;
      return true;
    case 'z':
      if (!selecting) return false;
      vi_view_prefix_ = key;
      return true;
    case 'q':
      // Requests and confirmations need a deliberate answer.
      if (!reviewing && (selecting || picker || target == Information || target == Debug || target == Tools ||
                         target == Links || target == Attachments || target == Config))
        event = Event::Escape;
      return false;
    case 'y':
      if (target == Information || target == Debug) event = Event::Character('w');
      return false;
    case 'd':
      if (picker && !reviewing) event = Event::CtrlD;
      return false;
    case '/':
      if (!picker || !context.catalog_search) return false;
      run_catalog_binding(CATALOG_SEARCH_BINDING);
      return true;
    case ':':
      vi_command_line_requested_ = true;
      event = Event::AltX;
      return false;
    default:
      break;
  }
  if (event == Event::CtrlF) event = Event::PageDown;
  if (event == Event::CtrlB) event = Event::PageUp;
  if (event == Event::CtrlD) move(half, HALF_PAGE_DOWN);
  if (event == Event::CtrlU) move(-half, HALF_PAGE_UP);
  if (event == Event::CtrlE) move(1, Event::ArrowDown);
  if (event == Event::CtrlY) move(-1, Event::ArrowUp);
  return false;
}

Element Tui::render_vi_draft() {
  const auto& vi = active_view().vi;
  const auto selection = vi.selection(draft_, cursor_);
  if (!selection || draft_.empty()) {
    const auto shape = vi.inserting() ? Screen::Cursor::Bar : Screen::Cursor::Block;
    return std::make_shared<CursorShapeElement>(input_->Render(), shape);
  }
  // FTXUI's input cannot highlight a range, so draw the same layout with the selection.
  const auto [first, last] = *selection;
  const std::string_view draft = draft_;
  Elements lines;
  for (std::size_t start = 0; start <= draft.size();) {
    const auto end = std::min(draft.find('\n', start), draft.size());
    Elements parts;
    const auto add = [&](std::size_t begin, std::size_t stop) {
      if (begin >= stop) return;
      const bool selected = begin >= static_cast<std::size_t>(first) && begin < static_cast<std::size_t>(last);
      auto part = text(std::string(draft.substr(begin, stop - begin)));
      if (selected) part |= style(StyleRole::Selection);
      if (begin == static_cast<std::size_t>(cursor_)) part |= focusCursorBlock;
      parts.push_back(std::move(part));
    };
    const auto clamp = [&](std::size_t offset) { return std::clamp(offset, start, end); };
    const auto cursor = static_cast<std::size_t>(cursor_);
    std::array cuts{
        start, clamp(first), clamp(last), clamp(cursor), clamp(cursor < end ? GlyphNext(draft, cursor) : cursor), end};
    std::ranges::sort(cuts);
    for (std::size_t index = 1; index < cuts.size(); ++index) add(cuts[index - 1], cuts[index]);
    if (start == end) {
      // Show an empty selected line as one cell.
      auto cell = text(" ");
      if (start >= static_cast<std::size_t>(first) && start <= static_cast<std::size_t>(last))
        cell |= style(StyleRole::Selection);
      if (start == cursor) cell |= focusCursorBlock;
      parts.push_back(std::move(cell));
    }
    lines.push_back(hbox(std::move(parts)));
    start = end + 1;
  }
  return vbox(std::move(lines)) | frame | xflex;
}

}  // namespace mitten::tui
