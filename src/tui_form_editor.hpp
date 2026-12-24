#pragma once

#include <ftxui/component/component_base.hpp>
#include <ftxui/component/component_options.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/dom/elements.hpp>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "elicitation.hpp"
#include "tui_style.hpp"

namespace mitten::tui {

// Internal events for half-page moves, which no terminal key sends directly.
inline const auto HALF_PAGE_UP = ftxui::Event::Special("half-page-up");
inline const auto HALF_PAGE_DOWN = ftxui::Event::Special("half-page-down");

// Moves a list selection for the arrow, Ctrl+P/N, Home, End, page and half-page keys, clamped to [0, count).
int move_selection(const ftxui::Event& event, int selected, int count, int page_size);
// Each review field uses one row for its label and one for its value.
int form_review_page_size(int available_rows);
ftxui::InputOption text_input_options(int& cursor, bool multiline = false);

// Editing state, input handling and rendering for one elicitation-style form.
//
// The editor never owns the form: callers pass the current form to every call, because agent questions, snippets and
// workspace options keep their forms elsewhere and the workspace form gains fields while it is edited. Choosing which
// form is active, and what submission or cancellation does, stays with the caller: input handling returns the
// requested action and the caller finishes the form, reporting failures through set_error().
//
// A separate form shows a review list of answers and edits one field at a time. An inline form shows every field in
// a scrollable view and only confirms an action that the last rendered frame showed in full.
class FormEditor {
public:
  enum class Mode { Review, Text, Choices };

  // The focused text input. Sensitive fields keep cut text private instead of using the shared kill buffer.
  struct TextField {
    std::string& text;
    int& cursor;
    const ftxui::Component& input;
    std::string* private_cut;
    bool multiline = false;
  };
  // Shared line-editing keys for the focused text input. Returns true when it consumed the event.
  using TextEditing = std::function<bool(const ftxui::Event&, const TextField&)>;

  // Owner-specific value changes in separate forms. Without a hook, the editor stores or erases the value itself.
  struct Hooks {
    // Receives a valid value. Returns true when the value was accepted and editing returns to the review list.
    std::function<bool(const acp::FormField&, acp::FormValue)> store;
    std::function<void(const acp::FormField&)> clear;
  };

  struct Heading {
    std::string text;
    StyleRole role = StyleRole::Heading;
  };
  struct Labels {
    std::string heading;
    std::string_view submit;
    std::string_view cancel;
    std::string_view directory_prefix{};
  };

  explicit FormEditor(const acp::ElicitationForm& form, bool inline_fields = false);
  // FTXUI inputs keep pointers to the text and cursor members.
  FormEditor(FormEditor&&) = delete;

  void set_hooks(Hooks hooks) { hooks_ = std::move(hooks); }

  Mode mode() const { return mode_; }
  // The focused field index, or the field count and beyond for the form actions.
  int selected() const { return selected_; }
  bool inline_fields() const { return inline_fields_; }
  const acp::FormValues& values() const { return values_; }
  // For owners that derive values, such as the workspace system prompt selection.
  acp::FormValues& values() { return values_; }
  const std::string& error() const { return error_; }
  void set_error(std::string error) { error_ = std::move(error); }
  std::optional<TextField> text_field();

  // Returns the action that the user chose to finish the form with.
  std::optional<acp::FormAction> handle(const ftxui::Event& event, const acp::ElicitationForm& form, int page_rows,
                                        const TextEditing& edit_text);
  std::optional<acp::FormAction> handle_inline(const ftxui::Event& event, const acp::ElicitationForm& form, int scroll,
                                               const TextEditing& edit_text);

  ftxui::Element render(const acp::ElicitationForm& form, int width, int height, const Labels& labels) const;
  // Reduces `height` to the rows used. The heading is shown in the first row when the caller does not frame the view.
  ftxui::Element render_inline(const acp::ElicitationForm& form, int width, int& height,
                               const std::optional<Heading>& heading);

private:
  void focus(const acp::ElicitationForm& form, bool from_below = false);
  void store(const acp::FormField& field, acp::FormValue value);
  void handle_edit(const ftxui::Event& event, const acp::FormField& field, int page_size, const TextEditing& edit_text);

  Mode mode_ = Mode::Review;
  bool inline_fields_;
  Hooks hooks_;
  acp::FormValues values_;
  std::string error_;
  int selected_ = 0;
  int choice_ = 0;
  std::vector<std::string> checked_;
  std::string text_;
  int cursor_ = 0;
  ftxui::Component input_;
  bool sensitive_ = false;
  bool multiline_ = false;
  std::string private_cut_;
  int top_ = 0;
  int bottom_ = 0;
  bool reveal_field_ = true;
  int visible_width_ = 0;
  int visible_height_ = 0;
  // The inline action shown in full by the last frame, which Enter may confirm.
  std::optional<acp::FormAction> rendered_action_;
};

}  // namespace mitten::tui
