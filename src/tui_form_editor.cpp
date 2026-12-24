#include "tui_form_editor.hpp"

#include <algorithm>
#include <format>
#include <ftxui/component/component.hpp>
#include <ftxui/screen/string.hpp>
#include <ranges>
#include <utility>

#include "tui_glyphs.hpp"
#include "tui_view.hpp"

namespace mitten::tui {

using namespace ftxui;

using acp::ElicitationForm;
using acp::form_value_label;
using acp::FormAction;
using acp::FormField;
using acp::FormValue;

namespace {

bool is_text_field(const FormField& field) {
  return field.type == FormField::Type::Text || field.type == FormField::Type::Number ||
         field.type == FormField::Type::Integer;
}

// Japanese input methods commonly send the ideographic space (U+3000) for the space bar.
bool is_space(const Event& event) { return event == Event::Character(' ') || event == Event::Character("　"); }

}  // namespace

int move_selection(const Event& event, int selected, int count, int page_size) {
  if (event == Event::ArrowUp || event == Event::CtrlP) --selected;
  if (event == Event::ArrowDown || event == Event::CtrlN) ++selected;
  if (event == Event::PageUp) selected -= page_size;
  if (event == Event::PageDown) selected += page_size;
  if (event == HALF_PAGE_UP) selected -= std::max(1, page_size / 2);
  if (event == HALF_PAGE_DOWN) selected += std::max(1, page_size / 2);
  if (event == Event::Home) selected = 0;
  if (event == Event::End) selected = count - 1;
  return std::clamp(selected, 0, count - 1);
}

int form_review_page_size(int available_rows) { return std::max(1, available_rows / 2); }

InputOption text_input_options(int& cursor, bool multiline) {
  auto options = InputOption::Default();
  options.cursor_position = &cursor;
  options.multiline = multiline;
  options.transform = [](InputState state) {
    if (state.is_placeholder) state.element |= dim;
    if (state.hovered && !state.focused) state.element |= underlined;
    return state.element;
  };
  return options;
}

FormEditor::FormEditor(const ElicitationForm& form, bool inline_fields) : inline_fields_(inline_fields) {
  input_ = Input(&text_, "Enter a value", text_input_options(cursor_));
  for (const auto& field : form.fields) {
    if (field.initial) values_.emplace(field.name, *field.initial);
  }
  if (inline_fields) focus(form);
}

std::optional<FormEditor::TextField> FormEditor::text_field() {
  if (mode_ != Mode::Text) return std::nullopt;
  return TextField{text_, cursor_, input_, sensitive_ ? &private_cut_ : nullptr, multiline_};
}

void FormEditor::focus(const ElicitationForm& form, bool from_below) {
  // Any answer edit first requires focus to leave the rendered confirmation action.
  rendered_action_.reset();
  mode_ = Mode::Review;
  choice_ = 0;
  reveal_field_ = true;
  sensitive_ = false;
  private_cut_.clear();
  if (selected_ >= std::ssize(form.fields)) return;
  const auto& field = form.fields[selected_];
  const auto value = values_.find(field.name);
  // Entering a stacked choice list from below starts at its last row, so Up keeps moving upward through it.
  if (from_below && !field.choices.empty()) choice_ = static_cast<int>(field.choices.size()) - 1;
  if (field.type == FormField::Type::Select && value != values_.end()) {
    choice_ = static_cast<int>(
        std::ranges::find(field.choices, std::get<std::string>(value->second), &acp::FormChoice::value) -
        field.choices.begin());
  }
  if (is_text_field(field)) {
    mode_ = Mode::Text;
    text_ = value == values_.end() ? "" : form_value_label(field, value->second);
    cursor_ = static_cast<int>(text_.size());
    // Inline fields render one input row, so they stay single-line.
    multiline_ = false;
    auto options = text_input_options(cursor_);
    sensitive_ = acp::sensitive_form_field(field);
    options.password = sensitive_;
    input_ = Input(&text_, "Enter a value", std::move(options));
  }
}

void FormEditor::store(const FormField& field, FormValue value) {
  if (!acp::valid_form_value(field, value)) {
    error_ = "Check the value for " + field.title;
    return;
  }
  error_.clear();
  if (hooks_.store) {
    // The hook may add fields, so `field` must not be used afterwards.
    if (hooks_.store(field, std::move(value))) mode_ = Mode::Review;
    return;
  }
  values_.insert_or_assign(field.name, std::move(value));
  mode_ = Mode::Review;
}

void FormEditor::handle_edit(const Event& event, const FormField& field, int page_size, const TextEditing& edit_text) {
  if (mode_ == Mode::Text) {
    if (event != Event::Return) {
      if (!edit_text(event, *text_field())) input_->OnEvent(event);
    } else if (field.type == FormField::Type::Text) {
      store(field, text_);
    } else if (const auto number = acp::read_form_value(field.type, text_)) {
      store(field, *number);
    } else {
      error_ = field.type == FormField::Type::Integer ? "Enter a 64-bit integer" : "Enter a number";
    }
    return;
  }

  choice_ = move_selection(event, choice_, static_cast<int>(field.choices.size()), page_size);
  const auto& choice = field.choices[choice_];
  if (field.type == FormField::Type::Select && event == Event::Return) {
    store(field, choice.value);
  } else if (field.type == FormField::Type::MultiSelect) {
    if (is_space(event)) {
      if (std::erase(checked_, choice.value) == 0) checked_.push_back(choice.value);
    } else if (event == Event::Return) {
      store(field, checked_);
    }
  }
}

std::optional<FormAction> FormEditor::handle(const Event& event, const ElicitationForm& form, int page_rows,
                                             const TextEditing& edit_text) {
  const auto& fields = form.fields;
  if (event == Event::CtrlC || (event == Event::Escape && mode_ == Mode::Review)) return FormAction::Cancel;
  if (event == Event::Escape) {
    mode_ = Mode::Review;
    error_.clear();
    return std::nullopt;
  }
  if (mode_ != Mode::Review) {
    handle_edit(event, fields[selected_], page_rows, edit_text);
    return std::nullopt;
  }
  const auto field_count = static_cast<int>(fields.size());
  const int review_rows = error_.empty() ? page_rows : page_rows - 1;
  selected_ = move_selection(event, selected_, field_count + 2, form_review_page_size(review_rows));
  if (selected_ >= field_count) {
    if (event != Event::Return) return std::nullopt;
    return selected_ == field_count ? FormAction::Accept : FormAction::Decline;
  }
  const auto& field = fields[selected_];
  if (event == Event::Backspace || event == Event::Delete) {
    error_.clear();
    if (hooks_.clear) {
      hooks_.clear(field);
    } else {
      values_.erase(field.name);
    }
    return std::nullopt;
  }
  if (event != Event::Return) return std::nullopt;
  error_.clear();
  const auto current = values_.find(field.name);
  if (field.type == FormField::Type::Boolean) {
    store(field, current == values_.end() || !std::get<bool>(current->second));
  } else if (!field.choices.empty()) {
    mode_ = Mode::Choices;
    choice_ = 0;
    checked_.clear();
    if (current != values_.end()) {
      if (const auto* selected = std::get_if<std::string>(&current->second)) {
        const auto choice = std::ranges::find(field.choices, *selected, &acp::FormChoice::value);
        if (choice != field.choices.end()) choice_ = static_cast<int>(choice - field.choices.begin());
      } else {
        checked_ = std::get<std::vector<std::string>>(current->second);
      }
    }
  } else {
    mode_ = Mode::Text;
    text_ = current == values_.end() ? "" : form_value_label(field, current->second);
    cursor_ = static_cast<int>(text_.size());
    if (field.multiline != multiline_) {
      multiline_ = field.multiline;
      input_ = Input(&text_, "Enter a value", text_input_options(cursor_, multiline_));
    }
  }
  return std::nullopt;
}

std::optional<FormAction> FormEditor::handle_inline(const Event& event, const ElicitationForm& form, int scroll,
                                                    const TextEditing& edit_text) {
  const auto count = static_cast<int>(form.fields.size());
  if (event == Event::Escape || event == Event::CtrlC) return FormAction::Cancel;
  if (scroll) {
    const auto top = std::clamp(top_ + scroll, 0, bottom_);
    if (top != top_) rendered_action_.reset();
    top_ = top;
    return std::nullopt;
  }
  if (event == Event::Return && selected_ >= count) {
    const auto action = selected_ == count ? FormAction::Accept : FormAction::Decline;
    if (rendered_action_ == action) return action;
    return std::nullopt;
  }
  const auto* focused = selected_ < count ? &form.fields[selected_] : nullptr;
  if (focused && mode_ != Mode::Text && !focused->choices.empty() &&
      (event == Event::ArrowUp || event == Event::ArrowDown || event == Event::CtrlP || event == Event::CtrlN)) {
    const int next = choice_ + (event == Event::ArrowDown || event == Event::CtrlN ? 1 : -1);
    if (next >= 0 && next < std::ssize(focused->choices)) {
      choice_ = next;
      if (focused->type == FormField::Type::Select) {
        values_.insert_or_assign(focused->name, focused->choices[next].value);
      }
      error_.clear();
      reveal_field_ = true;
      return std::nullopt;
    }
  }
  const auto& bytes = event.input();
  const bool backward = event == Event::ArrowUp || event == Event::CtrlP || event == Event::TabReverse ||
                        bytes == "\x1b[9;2u" || bytes == "\x1b[27;2;9~";
  const bool forward = event == Event::ArrowDown || event == Event::CtrlN || event == Event::Tab ||
                       bytes == "\x1b[9u" || bytes == "\x1b[9;1u";
  if (backward || forward || event == Event::Return) {
    error_.clear();
    if (mode_ == Mode::Text) {
      const auto& field = form.fields[selected_];
      if (text_.empty()) {
        const auto previous = values_.find(field.name);
        if (previous != values_.end() && previous->second != FormValue{std::string{}}) values_.erase(previous);
      } else {
        const auto value = field.type == FormField::Type::Text ? std::optional<FormValue>{text_}
                                                               : acp::read_form_value(field.type, text_);
        if (!value || !acp::valid_form_value(field, *value)) {
          error_ = "Check the value for " + field.title;
          reveal_field_ = true;
          return std::nullopt;
        }
        values_.insert_or_assign(field.name, *value);
      }
    }
    if (event == Event::Return) {
      reveal_field_ = true;
      return std::nullopt;
    }
    selected_ = (selected_ + (backward ? count + 1 : 1)) % (count + 2);
    focus(form, backward);
    return std::nullopt;
  }
  if (selected_ >= count) return std::nullopt;
  const auto& field = form.fields[selected_];
  if (mode_ == Mode::Text) {
    if (edit_text(event, *text_field()) || input_->OnEvent(event)) {
      error_.clear();
      reveal_field_ = true;
    }
  } else if (event == Event::Delete) {
    values_.erase(field.name);
    error_.clear();
    reveal_field_ = true;
  } else if (field.type == FormField::Type::Boolean && is_space(event)) {
    const auto value = values_.find(field.name);
    values_.insert_or_assign(field.name, value == values_.end() || !std::get<bool>(value->second));
    error_.clear();
    reveal_field_ = true;
  } else if (!field.choices.empty() && is_space(event)) {
    const auto& value = field.choices[choice_].value;
    if (field.type == FormField::Type::Select) {
      values_.insert_or_assign(field.name, value);
      // A single choice is settled, so continue with the next question.
      error_.clear();
      selected_ = (selected_ + 1) % (count + 2);
      focus(form);
      return std::nullopt;
    }
    auto [selected, _] = values_.try_emplace(field.name, std::vector<std::string>{});
    auto& checked = std::get<std::vector<std::string>>(selected->second);
    if (std::erase(checked, value) == 0) checked.push_back(value);
    error_.clear();
    reveal_field_ = true;
  }
  return std::nullopt;
}

Element FormEditor::render(const ElicitationForm& form, int width, int height, const Labels& labels) const {
  std::vector<Row> rows;
  std::vector<RowSuffix> suffixes;
  const std::string body_indent(FORM_BODY_INDENT, ' ');
  wrap(rows, labels.heading, width, StyleRole::Heading);
  if (labels.directory_prefix.empty()) {
    wrap(rows, form.message, width, StyleRole::Secondary);
  } else {
    rows.push_back({fit_tail(display_text(form.message, false), width), StyleRole::Secondary});
  }
  rows.push_back({});
  int bottom = 0;
  const auto control = [&](std::string label, bool focused, StyleRole role, std::string_view mark = "") {
    if (focused) bottom = static_cast<int>(rows.size());
    append_form_control(rows, suffixes, width, std::move(label), focused, role, mark);
  };
  const bool editing_text = mode_ == Mode::Text;
  if (mode_ == Mode::Review) {
    const auto count = static_cast<int>(form.fields.size());
    for (int index = 0; index < count; ++index) {
      const auto& field = form.fields[index];
      const bool focused = index == selected_;
      if (focused) bottom = static_cast<int>(rows.size()) + 1;
      const auto value = values_.find(field.name);
      const bool directory = !labels.directory_prefix.empty() && field.name.starts_with(labels.directory_prefix);
      append_form_field(rows, suffixes, width, display_text(field.title, false) + (field.required ? " (required)" : ""),
                        value == values_.end() ? std::nullopt : std::optional{form_value_label(field, value->second)},
                        focused, directory);
    }
    if (count) rows.push_back({});
    control(std::format("[ {} ]", labels.submit), selected_ == count, StyleRole::Action);
    control(std::format("[ {} ]", labels.cancel), selected_ == count + 1, StyleRole::Action);
  } else {
    const auto& field = form.fields[selected_];
    wrap(rows, field.title + (field.required ? " (required)" : ""), width, StyleRole::Heading, "  ");
    if (!field.description.empty()) wrap(rows, field.description, width, StyleRole::Secondary, body_indent);
    if (field.format) wrap(rows, "Format  " + *field.format, width, StyleRole::Secondary, body_indent);
    bottom = static_cast<int>(rows.size()) - 1;
    if (!field.choices.empty()) rows.push_back({});
    const auto current = values_.find(field.name);
    const auto* single = current == values_.end() ? nullptr : std::get_if<std::string>(&current->second);
    for (int index = 0; index < std::ssize(field.choices); ++index) {
      const auto& choice = field.choices[index];
      const auto mark =
          field.type == FormField::Type::MultiSelect
              ? (std::ranges::contains(checked_, choice.value) ? glyph::CHECKBOX_CHECKED : glyph::CHECKBOX_UNCHECKED)
              : (single && *single == choice.value ? glyph::RADIO_SELECTED : glyph::RADIO_UNSELECTED);
      control(display_text(choice.title, false), index == choice_, StyleRole::Plain, mark);
    }
  }
  // A multiline input grows with its text up to half of the view, keeping at least one row for the field heading.
  const int input_rows =
      !editing_text ? 0
      : multiline_  ? std::clamp(static_cast<int>(std::ranges::count(text_, '\n')) + 1, 1, std::max(1, height / 2))
                    : 1;
  const bool error = !error_.empty() && height > input_rows;
  const auto menu_height = height - input_rows - error;
  Elements layout;
  if (menu_height > 0) {
    const int top = std::max(0, bottom + 1 - menu_height);
    layout.push_back(render_rows(rows, top, menu_height, -1, -1, std::nullopt, suffixes));
  }
  if (editing_text) {
    layout.push_back(hbox({text(std::format("{}{} ", body_indent, glyph::FORM_INPUT_MARKER)) | style(StyleRole::Action),
                           input_->Render() | flex}) |
                     size(HEIGHT, EQUAL, input_rows));
  }
  if (error) layout.push_back(text(display_text(error_, false)) | style(StyleRole::Warning));
  return vbox(std::move(layout));
}

Element FormEditor::render_inline(const ElicitationForm& form, int width, int& height,
                                  const std::optional<Heading>& heading) {
  std::vector<Row> rows;
  if (heading) wrap(rows, heading->text, width, heading->role);
  wrap(rows, form.message, width);
  // Text inputs and their previews each occupy one row, regardless of focus or answer length.
  const std::string body_indent(FORM_BODY_INDENT, ' ');
  const auto count = static_cast<int>(form.fields.size());
  int focus = 0;
  int first = 0;
  std::vector<RowSuffix> suffixes;
  for (int index = 0; index < count; ++index) {
    const auto& field = form.fields[index];
    const auto value = values_.find(field.name);
    const bool selected = index == selected_;
    const auto marker = selected ? glyph::FOCUS_MARKER : " ";
    const auto label_row = rows.size();
    if (selected) first = focus = static_cast<int>(label_row);
    wrap(rows, field.title + (field.required ? " (required)" : ""), width,
         selected ? StyleRole::Heading : StyleRole::Plain, std::format("{} ", marker), selected);
    const auto counter = std::format("{}/{}", index + 1, count);
    if (rows[label_row].text.size() + 2 + counter.size() <= static_cast<std::size_t>(width)) {
      rows[label_row].spans.push_back({rows[label_row].text.size() + 2, counter.size(), StyleRole::Secondary});
      rows[label_row].text += "  " + counter;
    }
    if (!field.description.empty()) wrap(rows, field.description, width, StyleRole::Secondary, body_indent);
    if (field.format) wrap(rows, "Format  " + *field.format, width, StyleRole::Secondary, body_indent);
    if (!field.choices.empty()) {
      const auto* multi = value == values_.end() ? nullptr : std::get_if<std::vector<std::string>>(&value->second);
      const auto* single = value == values_.end() ? nullptr : std::get_if<std::string>(&value->second);
      for (int choice = 0; choice < std::ssize(field.choices); ++choice) {
        if (selected && choice == choice_) focus = static_cast<int>(rows.size());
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
    if (selected && mode_ == Mode::Text) {
      auto prefix = std::format("{}{} ", body_indent, glyph::FORM_INPUT_MARKER);
      if (width < string_width(prefix) + 2) prefix.clear();
      rows.push_back({std::move(prefix), StyleRole::Action});
      suffixes.push_back({focus, input_->Render() | size(HEIGHT, EQUAL, 1) | xflex});
    } else {
      const bool answered = value != values_.end();
      const auto answer = !answered                          ? std::string(glyph::UNANSWERED_FIELD)
                          : acp::sensitive_form_field(field) ? std::string("[hidden]")
                                                             : form_value_label(field, value->second);
      const auto role = answered ? StyleRole::Plain : StyleRole::Secondary;
      if (is_text_field(field)) {
        rows.push_back({fit_head(body_indent + display_text(answer, false), width), role});
      } else {
        wrap(rows, answer, width, role, body_indent);
      }
    }
  }
  if (selected_ >= count) {
    first = focus = static_cast<int>(rows.size()) + (selected_ > count);
  }
  rows.push_back(
      {std::format("{} Submit answer", selected_ == count ? glyph::FOCUS_MARKER : " "), StyleRole::Action});
  rows.push_back(
      {std::format("{} Decline", selected_ == count + 1 ? glyph::FOCUS_MARKER : " "), StyleRole::Warning});
  const bool error = !error_.empty() && height > 1;
  height = std::min(height, static_cast<int>(rows.size()) + error);
  const int visible = height - error;
  bottom_ = last_page(rows.size(), visible);
  const bool layout_changed = visible_width_ != width || visible_height_ != visible;
  visible_width_ = width;
  visible_height_ = visible;
  if (std::exchange(reveal_field_, false) || layout_changed) {
    top_ = std::clamp(top_, std::min(first, std::max(0, focus - visible + 1)), first);
    if (focus >= top_ + visible) top_ = focus - visible + 1;
  }
  top_ = std::clamp(top_, 0, bottom_);
  rendered_action_.reset();
  if (selected_ >= count && focus >= top_ && focus < top_ + visible && string_width(rows[focus].text) <= width) {
    rendered_action_ = selected_ == count ? FormAction::Accept : FormAction::Decline;
  }
  Elements layout{render_rows(rows, top_, visible, focus, focus + 1, std::nullopt, suffixes)};
  if (error) layout.push_back(text(fit_head(display_text(error_, false), width)) | style(StyleRole::Warning));
  return vbox(std::move(layout));
}

}  // namespace mitten::tui
