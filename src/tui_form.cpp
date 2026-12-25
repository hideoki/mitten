#include <algorithm>
#include <cctype>
#include <ftxui/component/component.hpp>
#include <ftxui/screen/string.hpp>
#include <ftxui/screen/terminal.hpp>
#include <ranges>
#include <utility>

#include "tui_app.hpp"

namespace mitten::tui {

using namespace ftxui;

FormEditor* Tui::form_editor(InteractionView* interaction) {
  if (interaction && interaction->form_editor) {
    return &*interaction->form_editor;
  }
  if (session_browser_ || active_session().state() == State::ClosingSession) return nullptr;
  if (active_view().directory_editor) return &active_view().directory_editor->editor;
  if (active_view().workspace_editor) return &active_view().workspace_editor->editor;
  if (active_view().schedule_editor) return &active_view().schedule_editor->editor;
  return active_view().snippet_editor ? &active_view().snippet_editor->form : nullptr;
}

const ElicitationForm& Tui::active_form() {
  if (auto* interaction = interaction_view(); interaction && interaction->form_editor) {
    return *interaction->question()->form();
  }
  if (active_view().directory_editor) return active_view().directory_editor->form;
  if (active_view().workspace_editor) return active_view().workspace_editor->form;
  if (active_view().schedule_editor) return active_view().schedule_editor->form;
  return active_view().snippet_editor->snippet.form;
}

void Tui::finish_form(FormEditor& editor, FormAction action) {
  if (auto* interaction = interaction_view(); interaction && interaction->form_editor) {
    if (const auto result = answer_elicitation(action, editor.values()); !result) editor.set_error(result.error());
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
  if (active_view().schedule_editor) {
    finish_schedule(editor, action);
    return;
  }
  if (action == FormAction::Accept) {
    const auto expanded =
        expand_prompt_snippet(active_view().snippet_editor->snippet, snippet_context(), editor.values());
    if (!expanded) {
      editor.set_error(expanded.error());
      return;
    }
    insert_draft(*expanded);
  }
  active_view().snippet_editor.reset();
}

FormEditor::TextEditing Tui::form_text_editing() {
  return [this](const Event& event, const FormEditor::TextField& field) {
    return handle_text_editing(event, {field.text, field.cursor, field.input, field.multiline, field.private_cut});
  };
}

Tui::WorkspaceEditor* Tui::editing_primary_directory() {
  auto& workspace = active_view().workspace_editor;
  if (palette_open_ || !workspace || !workspace->editing_primary_directory()) return nullptr;
  return form_editor(interaction_view()) == &workspace->editor ? &*workspace : nullptr;
}

void Tui::sync_directory_field(bool adopt) {
  // The palette owns the directory search while it is open.
  if (palette_open_) return;
  auto* workspace = editing_primary_directory();
  if (!workspace) {
    if (directory_query_) {
      workspace_file_search_.cancel();
      directory_query_.reset();
      directory_choices_.reset();
    }
    return;
  }
  const auto& text = workspace->editor.text_field()->text;
  if (directory_query_ != text) {
    directory_query_ = text;
    directory_choices_.reset();
    directory_field_selected_ = 0;
    workspace_file_search_.request_directories(workspace->base, text);
  }
  // Results are adopted only while rendering, so selection and Tab act on candidates the user has seen.
  if (adopt && !directory_choices_) directory_choices_ = workspace_file_search_.take_matches();
}

bool Tui::handle_directory_field(const Event& event, FormEditor& editor) {
  auto* workspace = editing_primary_directory();
  if (!workspace || &workspace->editor != &editor) return false;
  sync_directory_field(false);
  const int count = directory_choice_count();
  if (event == Event::ArrowUp || event == Event::ArrowDown || event == Event::CtrlP || event == Event::CtrlN) {
    if (count) directory_field_selected_ = move_selection(event, directory_field_selected_, count, 1);
    return true;
  }
  if (event != Event::Tab) return false;
  if (directory_field_selected_ < count) {
    const auto field = editor.text_field();
    field->text = directory_choice(directory_field_selected_).name;
    field->cursor = static_cast<int>(field->text.size());
  }
  return true;
}

void Tui::handle_form(const Event& event, FormEditor& editor, int scroll) {
  if (handle_directory_field(event, editor)) return;
  const auto& form = active_form();
  const auto edit_text = form_text_editing();
  const auto action = editor.inline_fields() ? editor.handle_inline(event, form, scroll, edit_text)
                                             : editor.handle(event, form, std::max(1, pane_height_ - 3), edit_text);
  if (action) finish_form(editor, *action);
}

void Tui::handle_url(const Event& event, const acp::UrlElicitation& request, int scroll) {
  auto& review = interaction_view()->url_review;
  if (scroll) review.top = std::clamp(review.top + scroll, 0, review.bottom);
  const auto [width, height] = terminal_size_();
  std::optional<FormAction> action;
  if (event == Event::Escape || event == Event::CtrlC) {
    action = FormAction::Cancel;
  } else if (event == Event::Character('d')) {
    action = FormAction::Decline;
  } else if (event == Event::Character('o') && review.reviewed && review.matches_terminal(width, height)) {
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

Element Tui::render_url(int width, const acp::UrlElicitation& request, int& height, bool framed) {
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
  const auto terminal = terminal_size_();
  review.update(width, static_cast<int>(rows.size()), visible, terminal.dimx, terminal.dimy);
  Elements layout{render_rows(rows, review.top, visible)};
  if (error) layout.push_back(text(fit_head(display_text(review.error, false), width)) | style(StyleRole::Warning));
  return vbox(std::move(layout));
}

Element Tui::render_form(int width, const FormEditor& editor) {
  const auto labels = [&]() -> FormEditor::Labels {
    if (const auto* interaction = interaction_view(); interaction && interaction->form_editor) {
      return {"Question from " + agent_name(*interaction->snapshot), "Submit answer", "Decline"};
    }
    if (const auto& directory = active_view().directory_editor) {
      return {"Directory for saved session", directory->edit_options ? "Continue to session options" : "Open session",
              "Cancel"};
    }
    if (const auto& workspace = active_view().workspace_editor) {
      const auto heading = workspace->mode == WorkspaceEditor::Mode::New       ? "Session options for new session"
                           : workspace->mode == WorkspaceEditor::Mode::Pending ? "Review additional workspace roots"
                                                                               : "Session options for reopening";
      return {heading, "Submit", "Cancel", WorkspaceEditor::DIRECTORY_FIELD_PREFIX};
    }
    if (active_view().schedule_editor) return {"Schedule prompt", "Schedule prompt", "Cancel"};
    return {"Prompt snippet", "Insert into prompt", "Cancel"};
  };
  if (editing_primary_directory()) {
    const int choices = std::clamp(directory_choice_count(), 1, std::max(1, pane_height_ / 2));
    return vbox({editor.render(active_form(), width, pane_height_ - choices, labels()),
                 render_rows(directory_choice_rows(width, choices, directory_field_selected_), 0, choices)});
  }
  return editor.render(active_form(), width, pane_height_, labels());
}

Element Tui::render_inline_form(int width, FormEditor& editor, int& height, bool framed) {
  std::optional<FormEditor::Heading> heading;
  if (!framed) {
    auto [text, role] = interaction_heading(ViewSurface::Form);
    heading.emplace(std::move(text), role);
  }
  return editor.render_inline(active_form(), width, height, heading);
}

}  // namespace mitten::tui
