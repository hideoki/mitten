#include "tui_form_editor.hpp"

#include <gtest/gtest.h>

#include <ftxui/component/event.hpp>

namespace mitten::tui {
namespace {

using acp::ElicitationForm;
using acp::FormAction;
using acp::FormField;
using ftxui::Event;

ElicitationForm sample_form() {
  return {"Configure",
          {
              FormField{"name", "Name", {}, FormField::Type::Text, true, {}},
              FormField{"api_token", "API token", {}, FormField::Type::Text, false, {}},
          }};
}

const FormEditor::TextEditing no_text_editing = [](const Event&, const FormEditor::TextField&) { return false; };

void type(FormEditor& editor, const ElicitationForm& form, std::string_view text, bool inline_fields) {
  for (const char ch : text) {
    const auto event = Event::Character(ch);
    inline_fields ? editor.handle_inline(event, form, 0, no_text_editing)
                  : editor.handle(event, form, 10, no_text_editing);
  }
}

TEST(TuiFormEditor, SeparateFormEditsReviewedFieldAndSubmits) {
  const auto form = sample_form();
  FormEditor editor(form);
  EXPECT_EQ(editor.handle(Event::Return, form, 10, no_text_editing), std::nullopt);
  ASSERT_EQ(editor.mode(), FormEditor::Mode::Text);
  type(editor, form, "Ada", false);
  EXPECT_EQ(editor.handle(Event::Return, form, 10, no_text_editing), std::nullopt);
  EXPECT_EQ(editor.mode(), FormEditor::Mode::Review);
  EXPECT_EQ(editor.values().at("name"), acp::FormValue{std::string("Ada")});

  // The caller finishes the form, so the editor only reports the chosen action.
  for (int step = 0; step < 2; ++step) editor.handle(Event::ArrowDown, form, 10, no_text_editing);
  EXPECT_EQ(editor.handle(Event::Return, form, 10, no_text_editing), FormAction::Accept);
  EXPECT_EQ(editor.handle(Event::Escape, form, 10, no_text_editing), FormAction::Cancel);
}

TEST(TuiFormEditor, HooksReplaceStoringAndClearing) {
  const auto form = sample_form();
  FormEditor editor(form);
  std::vector<std::string> stored;
  std::vector<std::string> cleared;
  editor.set_hooks({
      .store =
          [&](const FormField& field, acp::FormValue) {
            stored.push_back(field.name);
            return false;
          },
      .clear = [&](const FormField& field) { cleared.push_back(field.name); },
  });
  editor.handle(Event::Return, form, 10, no_text_editing);
  type(editor, form, "x", false);
  editor.handle(Event::Return, form, 10, no_text_editing);
  EXPECT_EQ(stored, std::vector<std::string>{"name"});
  // A rejected value keeps the field in edit mode without storing it.
  EXPECT_EQ(editor.mode(), FormEditor::Mode::Text);
  EXPECT_FALSE(editor.values().contains("name"));

  editor.handle(Event::Escape, form, 10, no_text_editing);
  editor.handle(Event::Delete, form, 10, no_text_editing);
  EXPECT_EQ(cleared, std::vector<std::string>{"name"});
}

TEST(TuiFormEditor, MultilineFieldKeepsNewlinesAndReturnStores) {
  ElicitationForm form{"Schedule", {FormField{"prompt", "Prompt", {}, FormField::Type::Text, true, {}}}};
  form.fields.front().initial = std::string("first");
  form.fields.front().multiline = true;
  FormEditor editor(form);
  editor.handle(Event::Return, form, 10, no_text_editing);
  auto field = editor.text_field();
  ASSERT_TRUE(field);
  EXPECT_TRUE(field->multiline);
  // The owner inserts a newline for the newline keys; Return still keeps the value.
  field->text.insert(static_cast<std::size_t>(field->cursor), "\n");
  ++field->cursor;
  type(editor, form, "second", false);
  EXPECT_EQ(editor.handle(Event::Return, form, 10, no_text_editing), std::nullopt);
  EXPECT_EQ(editor.mode(), FormEditor::Mode::Review);
  EXPECT_EQ(editor.values().at("prompt"), acp::FormValue{std::string("first\nsecond")});

  // Single-line fields stay single-line.
  const auto single = sample_form();
  FormEditor plain(single);
  plain.handle(Event::Return, single, 10, no_text_editing);
  ASSERT_TRUE(plain.text_field());
  EXPECT_FALSE(plain.text_field()->multiline);
}

TEST(TuiFormEditor, InlineSubmitRequiresRenderedAction) {
  const auto form = sample_form();
  FormEditor editor(form, true);
  type(editor, form, "Ada", true);
  for (int step = 0; step < 2; ++step) editor.handle_inline(Event::Tab, form, 0, no_text_editing);
  EXPECT_EQ(editor.values().at("name"), acp::FormValue{std::string("Ada")});
  EXPECT_EQ(editor.handle_inline(Event::Return, form, 0, no_text_editing), std::nullopt);

  int height = 3;
  editor.render_inline(form, 60, height, std::nullopt);
  EXPECT_EQ(editor.handle_inline(Event::Return, form, 0, no_text_editing), FormAction::Accept);

  // Scrolling away hides the action again until the next frame shows it.
  editor.handle_inline(Event::PageUp, form, -3, no_text_editing);
  EXPECT_EQ(editor.handle_inline(Event::Return, form, 0, no_text_editing), std::nullopt);
}

TEST(TuiFormEditor, SensitiveInlineFieldKeepsCutTextPrivate) {
  const auto form = sample_form();
  FormEditor editor(form, true);
  ASSERT_TRUE(editor.text_field());
  EXPECT_EQ(editor.text_field()->private_cut, nullptr);
  editor.handle_inline(Event::Tab, form, 0, no_text_editing);
  ASSERT_TRUE(editor.text_field());
  EXPECT_NE(editor.text_field()->private_cut, nullptr);
}

}  // namespace
}  // namespace mitten::tui
