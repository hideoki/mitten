#include <algorithm>
#include <cctype>
#include <format>
#include <ftxui/component/component.hpp>
#include <ftxui/screen/string.hpp>
#include <ftxui/screen/terminal.hpp>
#include <ranges>
#include <utility>

#include "tui_app.hpp"
#include "tui_glyphs.hpp"

namespace mitten::tui {

using namespace ftxui;

using acp_v1::form_value_label;

namespace {

constexpr int FORM_BODY_INDENT = 4;

bool is_text_field(const FormField& field) {
  return field.type == FormField::Type::Text || field.type == FormField::Type::Number ||
         field.type == FormField::Type::Integer;
}

// Japanese input methods commonly send the ideographic space (U+3000) for the space bar.
bool is_space(const Event& event) { return event == Event::Character(' ') || event == Event::Character("\u3000"); }

}  // namespace

Tui::FormEditor::FormEditor(const ElicitationForm& form, bool inline_fields) : inline_fields(inline_fields) {
  input = Input(&text, "Enter a value", text_input_options(cursor));
  for (const auto& field : form.fields) {
    if (field.initial) values.emplace(field.name, *field.initial);
  }
  if (inline_fields) focus(form);
}

void Tui::FormEditor::focus(const ElicitationForm& form, bool from_below) {
  // Any answer edit first requires focus to leave the rendered confirmation action.
  rendered_action.reset();
  mode = Mode::Review;
  choice = 0;
  reveal_field = true;
  sensitive = false;
  private_cut.clear();
  if (selected >= std::ssize(form.fields)) return;
  const auto& field = form.fields[selected];
  const auto value = values.find(field.name);
  // Entering a stacked choice list from below starts at its last row, so Up keeps moving upward through it.
  if (from_below && !field.choices.empty()) choice = static_cast<int>(field.choices.size()) - 1;
  if (field.type == FormField::Type::Select && value != values.end()) {
    choice = static_cast<int>(
        std::ranges::find(field.choices, std::get<std::string>(value->second), &acp_v1::FormChoice::value) -
        field.choices.begin());
  }
  if (is_text_field(field)) {
    mode = Mode::Text;
    text = value == values.end() ? "" : form_value_label(field, value->second);
    cursor = static_cast<int>(text.size());
    auto options = text_input_options(cursor);
    sensitive = acp_v1::sensitive_form_field(field);
    options.password = sensitive;
    input = Input(&text, "Enter a value", std::move(options));
  }
}

void Tui::store_form_value(FormEditor& editor, const FormField& field, FormValue value) {
  if (!acp_v1::valid_form_value(field, value)) {
    editor.error = "Check the value for " + field.title;
    return;
  }
  editor.error.clear();
  auto& workspace = active_view().workspace_editor;
  const bool session_options = workspace && &editor == &workspace->editor;
  if (session_options && field.name == WorkspaceEditor::SYSTEM_PROMPT_FIELD) {
    if (workspace->select_system_prompt(std::get<std::string>(value))) editor.mode = FormEditor::Mode::Review;
    return;
  }
  editor.values.insert_or_assign(field.name, std::move(value));
  editor.mode = FormEditor::Mode::Review;
  if (session_options && &field == &workspace->form.fields.back() &&
      !std::get<std::string>(editor.values.at(field.name)).empty()) {
    workspace->add_directory_field();
  }
}

void Tui::handle_form_edit(const Event& event, FormEditor& editor, const FormField& field) {
  if (editor.mode == FormEditor::Mode::Text) {
    if (event != Event::Return) {
      if (!handle_text_editing(event, {editor.text, editor.cursor, editor.input})) editor.input->OnEvent(event);
    } else if (field.type == FormField::Type::Text) {
      store_form_value(editor, field, editor.text);
    } else if (const auto number = acp_v1::read_form_value(field.type, editor.text)) {
      store_form_value(editor, field, *number);
    } else {
      editor.error = field.type == FormField::Type::Integer ? "Enter a 64-bit integer" : "Enter a number";
    }
    return;
  }

  editor.choice =
      move_selection(event, editor.choice, static_cast<int>(field.choices.size()), std::max(1, pane_height_ - 3));
  const auto& choice = field.choices[editor.choice];
  if (field.type == FormField::Type::Select && event == Event::Return) {
    store_form_value(editor, field, choice.value);
  } else if (field.type == FormField::Type::MultiSelect) {
    if (is_space(event)) {
      if (std::erase(editor.checked, choice.value) == 0) editor.checked.push_back(choice.value);
    } else if (event == Event::Return) {
      store_form_value(editor, field, editor.checked);
    }
  }
}

Tui::FormEditor* Tui::form_editor(InteractionView* interaction) {
  if (interaction && interaction->form_editor) {
    return &*interaction->form_editor;
  }
  if (session_browser_ || active_session().state() == State::ClosingSession) return nullptr;
  if (active_view().directory_editor) return &active_view().directory_editor->editor;
  if (active_view().workspace_editor) return &active_view().workspace_editor->editor;
  return active_view().snippet_editor ? &active_view().snippet_editor->form : nullptr;
}

const ElicitationForm& Tui::active_form() {
  if (auto* interaction = interaction_view(); interaction && interaction->form_editor) {
    return *interaction->question()->form();
  }
  if (active_view().directory_editor) return active_view().directory_editor->form;
  if (active_view().workspace_editor) return active_view().workspace_editor->form;
  return active_view().snippet_editor->snippet.form;
}

void Tui::finish_form(FormEditor& editor, FormAction action) {
  if (auto* interaction = interaction_view(); interaction && interaction->form_editor) {
    if (const auto result = answer_elicitation(action, editor.values); !result) editor.error = result.error();
    return;
  }
  if (active_view().directory_editor) {
    finish_directory(editor, action);
    return;
  }
  if (active_view().workspace_editor) {
    finish_workspace(editor, action);
    return;
  }
  if (action == FormAction::Accept) {
    const auto expanded =
        expand_prompt_snippet(active_view().snippet_editor->snippet, snippet_context(), editor.values);
    if (!expanded) {
      editor.error = expanded.error();
      return;
    }
    insert_draft(*expanded);
  }
  active_view().snippet_editor.reset();
}

void Tui::handle_form(const Event& event, FormEditor& editor) {
  const auto& fields = active_form().fields;
  if (event == Event::CtrlC || (event == Event::Escape && editor.mode == FormEditor::Mode::Review)) {
    finish_form(editor, FormAction::Cancel);
    return;
  }
  if (event == Event::Escape) {
    editor.mode = FormEditor::Mode::Review;
    editor.error.clear();
    return;
  }
  if (editor.mode != FormEditor::Mode::Review) {
    handle_form_edit(event, editor, fields[editor.selected]);
    return;
  }
  const auto field_count = static_cast<int>(fields.size());
  editor.selected = move_selection(event, editor.selected, field_count + 2, std::max(1, pane_height_ - 3));
  if (editor.selected >= field_count) {
    if (event == Event::Return) {
      const auto action = editor.selected == field_count ? FormAction::Accept : FormAction::Decline;
      finish_form(editor, action);
    }
    return;
  }
  const auto& field = fields[editor.selected];
  if (event == Event::Backspace || event == Event::Delete) {
    editor.error.clear();
    if (auto& workspace = active_view().workspace_editor;
        workspace && &editor == &workspace->editor && field.name == WorkspaceEditor::SYSTEM_PROMPT_FIELD) {
      workspace->select_system_prompt("preset");
    } else {
      editor.values.erase(field.name);
    }
    return;
  }
  if (event != Event::Return) {
    return;
  }
  editor.error.clear();
  const auto current = editor.values.find(field.name);
  if (field.type == FormField::Type::Boolean) {
    store_form_value(editor, field, current == editor.values.end() || !std::get<bool>(current->second));
  } else if (!field.choices.empty()) {
    editor.mode = FormEditor::Mode::Choices;
    editor.choice = 0;
    editor.checked.clear();
    if (current != editor.values.end()) {
      if (const auto* selected = std::get_if<std::string>(&current->second)) {
        const auto choice = std::ranges::find(field.choices, *selected, &acp_v1::FormChoice::value);
        if (choice != field.choices.end()) editor.choice = static_cast<int>(choice - field.choices.begin());
      } else {
        editor.checked = std::get<std::vector<std::string>>(current->second);
      }
    }
  } else {
    editor.mode = FormEditor::Mode::Text;
    editor.text = current == editor.values.end() ? "" : form_value_label(field, current->second);
    editor.cursor = static_cast<int>(editor.text.size());
  }
}

void Tui::handle_inline_form(const Event& event, FormEditor& editor, int scroll) {
  const auto& form = active_form();
  const auto count = static_cast<int>(form.fields.size());
  if (event == Event::Escape || event == Event::CtrlC) {
    finish_form(editor, FormAction::Cancel);
    return;
  }
  if (scroll) {
    const auto top = std::clamp(editor.top + scroll, 0, editor.bottom);
    if (top != editor.top) editor.rendered_action.reset();
    editor.top = top;
    return;
  }
  if (event == Event::Return && editor.selected >= count) {
    const auto action = editor.selected == count ? FormAction::Accept : FormAction::Decline;
    if (editor.rendered_action == action) finish_form(editor, action);
    return;
  }
  const auto* focused = editor.selected < count ? &form.fields[editor.selected] : nullptr;
  if (focused && editor.mode != FormEditor::Mode::Text && !focused->choices.empty() &&
      (event == Event::ArrowUp || event == Event::ArrowDown || event == Event::CtrlP || event == Event::CtrlN)) {
    const int next = editor.choice + (event == Event::ArrowDown || event == Event::CtrlN ? 1 : -1);
    if (next >= 0 && next < std::ssize(focused->choices)) {
      editor.choice = next;
      if (focused->type == FormField::Type::Select) {
        editor.values.insert_or_assign(focused->name, focused->choices[next].value);
      }
      editor.error.clear();
      editor.reveal_field = true;
      return;
    }
  }
  const auto& bytes = event.input();
  const bool backward = event == Event::ArrowUp || event == Event::CtrlP || event == Event::TabReverse ||
                        bytes == "\x1b[9;2u" || bytes == "\x1b[27;2;9~";
  const bool forward = event == Event::ArrowDown || event == Event::CtrlN || event == Event::Tab ||
                       bytes == "\x1b[9u" || bytes == "\x1b[9;1u";
  if (backward || forward || event == Event::Return) {
    editor.error.clear();
    if (editor.mode == FormEditor::Mode::Text) {
      const auto& field = form.fields[editor.selected];
      if (editor.text.empty()) {
        const auto previous = editor.values.find(field.name);
        if (previous != editor.values.end() && previous->second != FormValue{std::string{}})
          editor.values.erase(previous);
      } else {
        const auto value = field.type == FormField::Type::Text ? std::optional<FormValue>{editor.text}
                                                               : acp_v1::read_form_value(field.type, editor.text);
        if (!value || !acp_v1::valid_form_value(field, *value)) {
          editor.error = "Check the value for " + field.title;
          editor.reveal_field = true;
          return;
        }
        editor.values.insert_or_assign(field.name, *value);
      }
    }
    if (event == Event::Return) {
      editor.reveal_field = true;
      return;
    }
    editor.selected = (editor.selected + (backward ? count + 1 : 1)) % (count + 2);
    editor.focus(form, backward);
    return;
  }
  if (editor.selected >= count) return;
  const auto& field = form.fields[editor.selected];
  if (editor.mode == FormEditor::Mode::Text) {
    if (handle_text_editing(event, {editor.text, editor.cursor, editor.input, false,
                                    editor.sensitive ? &editor.private_cut : nullptr}) ||
        editor.input->OnEvent(event)) {
      editor.error.clear();
      editor.reveal_field = true;
    }
  } else if (event == Event::Delete) {
    editor.values.erase(field.name);
    editor.error.clear();
    editor.reveal_field = true;
  } else if (field.type == FormField::Type::Boolean && is_space(event)) {
    const auto value = editor.values.find(field.name);
    editor.values.insert_or_assign(field.name, value == editor.values.end() || !std::get<bool>(value->second));
    editor.error.clear();
    editor.reveal_field = true;
  } else if (!field.choices.empty() && is_space(event)) {
    const auto& value = field.choices[editor.choice].value;
    if (field.type == FormField::Type::Select) {
      editor.values.insert_or_assign(field.name, value);
      // A single choice is settled, so continue with the next question.
      editor.error.clear();
      editor.selected = (editor.selected + 1) % (count + 2);
      editor.focus(form);
      return;
    } else {
      auto [selected, _] = editor.values.try_emplace(field.name, std::vector<std::string>{});
      auto& checked = std::get<std::vector<std::string>>(selected->second);
      if (std::erase(checked, value) == 0) checked.push_back(value);
    }
    editor.error.clear();
    editor.reveal_field = true;
  }
}

void Tui::handle_url(const Event& event, const acp_v1::UrlElicitation& request, int scroll) {
  auto& review = interaction_view()->url_review;
  if (scroll) review.top = std::clamp(review.top + scroll, 0, review.bottom);
  const auto [width, height] = Terminal::Size();
  std::optional<FormAction> action;
  if (event == Event::Escape || event == Event::CtrlC) {
    action = FormAction::Cancel;
  } else if (event == Event::Character('d')) {
    action = FormAction::Decline;
  } else if (event == Event::Character('o') && review.reviewed && width == review.width &&
             height == review.terminal_height) {
    AgentCommand command{.argv = desktop_open_command(settings_.open_url_command, request.url), .env = {}};
    if (const auto result = link_openers_.open(std::move(command), {}, 0); !result) {
      review.error = result.error();
      return;
    }
    action = FormAction::Accept;
  }
  if (action) {
    if (const auto result = answer_elicitation(*action, std::nullopt); !result) review.error = result.error();
  }
}

Element Tui::render_url(int width, const acp_v1::UrlElicitation& request, int& height, bool framed) {
  auto& interaction = *interaction_view();
  std::vector<Row> rows;
  if (!framed) {
    const auto heading = interaction_heading(ViewSurface::Url);
    wrap(rows, heading.text, width, heading.role);
  }
  wrap(rows, request.message, width);
  wrap(rows, request.host, width, StyleRole::Heading, "Host  ");
  wrap(rows, request.url, width, StyleRole::Plain, "URL   ");
  if (request.url.find(':') == 4) wrap(rows, "This URL uses unencrypted HTTP.", width, StyleRole::Warning);
  auto host = request.host;
  std::ranges::transform(host, host.begin(), [](unsigned char c) { return std::tolower(c); });
  if (host.starts_with("xn--") || host.contains(".xn--")) {
    wrap(rows, "This hostname contains Punycode. Check the destination carefully.", width, StyleRole::Warning);
  }
  auto& review = interaction.url_review;
  const bool error = !review.error.empty() && height > 1;
  height = std::min(height, static_cast<int>(rows.size()) + error);
  const int visible = height - error;
  const int terminal_height = Terminal::Size().dimy;
  if (review.width != width || review.terminal_height != terminal_height || review.visible_height != visible) {
    review.width = width;
    review.terminal_height = terminal_height;
    review.visible_height = visible;
    review.reviewed_rows = 0;
  }
  review.bottom = last_page(rows.size(), visible);
  review.top = std::clamp(review.top, 0, review.bottom);
  if (review.top <= review.reviewed_rows) review.reviewed_rows = std::max(review.reviewed_rows, review.top + visible);
  review.reviewed = review.reviewed_rows >= std::ssize(rows);
  Elements layout{render_rows(rows, review.top, visible)};
  if (error) layout.push_back(text(fit_head(display_text(review.error, false), width)) | style(StyleRole::Warning));
  return vbox(std::move(layout));
}

Element Tui::render_form(int width, const FormEditor& editor) {
  const auto& form = active_form();
  const auto* interaction = interaction_view();
  const bool agent_form = interaction && interaction->form_editor;
  const bool workspace = !agent_form && active_view().workspace_editor.has_value() &&
                         !active_view().directory_editor.has_value();
  const bool snippet = !agent_form && !workspace;
  std::vector<Row> rows;
  if (workspace) {
    wrap(rows, form.message, width, StyleRole::Heading);
  } else {
    wrap(rows, snippet ? "Prompt snippet" : "Question from " + agent_name(*interaction->snapshot), width,
         StyleRole::Heading);
    wrap(rows, form.message, width);
  }
  int selection = static_cast<int>(rows.size());
  const bool editing_text = editor.mode == FormEditor::Mode::Text;
  if (editor.mode == FormEditor::Mode::Review) {
    selection += editor.selected;
    for (const auto& field : form.fields) {
      const auto value = editor.values.find(field.name);
      const auto label = display_text(field.title, false) + (field.required ? " (required)" : "");
      const auto response =
          value == editor.values.end() ? std::string(glyph::UNANSWERED_FIELD) : form_value_label(field, value->second);
      rows.push_back({label + "  " + display_text(response, false)});
    }
    rows.push_back({workspace ? "Submit" : snippet ? "Insert into prompt" : "Submit answer", StyleRole::Action});
    rows.push_back({agent_form ? "Decline" : "Cancel", StyleRole::Warning});
  } else {
    const auto& field = form.fields[editor.selected];
    wrap(rows, field.title, width, StyleRole::Heading);
    if (!field.description.empty()) wrap(rows, field.description, width, StyleRole::Secondary);
    if (field.format) wrap(rows, "Format  " + *field.format, width, StyleRole::Secondary);
    selection = static_cast<int>(rows.size()) + editor.choice;
    for (const auto& choice : field.choices) {
      const auto prefix =
          field.type == FormField::Type::MultiSelect
              ? std::format("{} ", std::ranges::contains(editor.checked, choice.value) ? glyph::CHECKBOX_CHECKED
                                                                                       : glyph::CHECKBOX_UNCHECKED)
              : std::string{};
      rows.push_back({prefix + display_text(choice.title, false)});
    }
  }
  const bool error = !editor.error.empty() && pane_height_ > editing_text;
  const auto height = pane_height_ - editing_text - error;
  Elements layout;
  if (height > 0) layout.push_back(render_menu(rows, height, selection));
  if (editing_text) {
    layout.push_back(hbox({text(std::format("{} ", glyph::FORM_INPUT_MARKER)) | style(StyleRole::Action),
                           editor.input->Render() | flex}) |
                     size(HEIGHT, EQUAL, 1));
  }
  if (error) layout.push_back(text(display_text(editor.error, false)) | style(StyleRole::Warning));
  return vbox(std::move(layout));
}

Element Tui::render_inline_form(int width, FormEditor& editor, int& height, bool framed) {
  const auto& form = active_form();
  std::vector<Row> rows;
  if (!framed) {
    const auto heading = interaction_heading(ViewSurface::Form);
    wrap(rows, heading.text, width, heading.role);
  }
  wrap(rows, form.message, width);
  // Text inputs and their previews each occupy one row, regardless of focus or answer length.
  const std::string body_indent(FORM_BODY_INDENT, ' ');
  const auto count = static_cast<int>(form.fields.size());
  int focus = 0;
  int first = 0;
  std::vector<RowSuffix> suffixes;
  for (int index = 0; index < count; ++index) {
    const auto& field = form.fields[index];
    const auto value = editor.values.find(field.name);
    const bool selected = index == editor.selected;
    const auto marker = selected ? glyph::FORM_FOCUS_MARKER : " ";
    const auto label_row = rows.size();
    if (selected) first = focus = static_cast<int>(label_row);
    wrap(rows, field.title + (field.required ? " (required)" : ""), width, selected ? StyleRole::Heading : StyleRole::Plain,
         std::format("{} ", marker), selected);
    const auto counter = std::format("{}/{}", index + 1, count);
    if (rows[label_row].text.size() + 2 + counter.size() <= static_cast<std::size_t>(width)) {
      rows[label_row].spans.push_back({rows[label_row].text.size() + 2, counter.size(), StyleRole::Secondary});
      rows[label_row].text += "  " + counter;
    }
    if (!field.description.empty()) wrap(rows, field.description, width, StyleRole::Secondary, body_indent);
    if (field.format) wrap(rows, "Format  " + *field.format, width, StyleRole::Secondary, body_indent);
    if (!field.choices.empty()) {
      const auto* multi = value == editor.values.end() ? nullptr : std::get_if<std::vector<std::string>>(&value->second);
      const auto* single = value == editor.values.end() ? nullptr : std::get_if<std::string>(&value->second);
      for (int choice = 0; choice < std::ssize(field.choices); ++choice) {
        if (selected && choice == editor.choice) focus = static_cast<int>(rows.size());
        const auto& item = field.choices[choice];
        const bool checked = (single && *single == item.value) || (multi && std::ranges::contains(*multi, item.value));
        const auto box = field.type == FormField::Type::Select
                             ? (checked ? glyph::RADIO_SELECTED : glyph::RADIO_UNSELECTED)
                             : (checked ? glyph::CHECKBOX_CHECKED : glyph::CHECKBOX_UNCHECKED);
        wrap(rows, std::format("{} {}", box, item.title), width, StyleRole::Plain, body_indent);
      }
      continue;
    }
    if (selected) focus = static_cast<int>(rows.size());
    if (selected && editor.mode == FormEditor::Mode::Text) {
      auto prefix = std::format("{}{} ", body_indent, glyph::FORM_INPUT_MARKER);
      if (width < string_width(prefix) + 2) prefix.clear();
      rows.push_back({std::move(prefix), StyleRole::Action});
      suffixes.push_back({focus, editor.input->Render() | size(HEIGHT, EQUAL, 1) | xflex});
    } else {
      const bool answered = value != editor.values.end();
      const auto answer = !answered                              ? std::string(glyph::UNANSWERED_FIELD)
                          : acp_v1::sensitive_form_field(field) ? std::string("[hidden]")
                                                                : form_value_label(field, value->second);
      const auto role = answered ? StyleRole::Plain : StyleRole::Secondary;
      if (is_text_field(field)) {
        rows.push_back({fit_head(body_indent + display_text(answer, false), width), role});
      } else {
        wrap(rows, answer, width, role, body_indent);
      }
    }
  }
  if (editor.selected >= count) {
    first = focus = static_cast<int>(rows.size()) + (editor.selected > count);
  }
  rows.push_back({std::format("{} Submit answer", editor.selected == count ? glyph::FORM_FOCUS_MARKER : " "),
                  StyleRole::Action});
  rows.push_back({std::format("{} Decline", editor.selected == count + 1 ? glyph::FORM_FOCUS_MARKER : " "),
                  StyleRole::Warning});
  const bool error = !editor.error.empty() && height > 1;
  height = std::min(height, static_cast<int>(rows.size()) + error);
  const int visible = height - error;
  editor.bottom = last_page(rows.size(), visible);
  const bool layout_changed = editor.visible_width != width || editor.visible_height != visible;
  editor.visible_width = width;
  editor.visible_height = visible;
  if (std::exchange(editor.reveal_field, false) || layout_changed) {
    editor.top = std::clamp(editor.top, std::min(first, std::max(0, focus - visible + 1)), first);
    if (focus >= editor.top + visible) editor.top = focus - visible + 1;
  }
  editor.top = std::clamp(editor.top, 0, editor.bottom);
  editor.rendered_action.reset();
  if (editor.selected >= count && focus >= editor.top && focus < editor.top + visible &&
      string_width(rows[focus].text) <= width) {
    editor.rendered_action = editor.selected == count ? FormAction::Accept : FormAction::Decline;
  }
  Elements layout{render_rows(rows, editor.top, visible, focus, focus + 1, std::nullopt, suffixes)};
  if (error) layout.push_back(text(fit_head(display_text(editor.error, false), width)) | style(StyleRole::Warning));
  return vbox(std::move(layout));
}

}  // namespace mitten::tui
