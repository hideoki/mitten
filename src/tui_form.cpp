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

void Tui::handle_form(const Event& event, FormEditor& editor, int scroll) {
  const auto& form = active_form();
  const auto edit_text = form_text_editing();
  const auto action = editor.inline_fields() ? editor.handle_inline(event, form, scroll, edit_text)
                                             : editor.handle(event, form, std::max(1, pane_height_ - 3), edit_text);
  if (action) finish_form(editor, *action);
}

void Tui::handle_url(const Event& event, const acp::UrlElicitation& request, int scroll) {
  auto& review = interaction_view()->url_review;
  if (scroll) review.top = std::clamp(review.top + scroll, 0, review.bottom);
  const auto [width, height] = Terminal::Size();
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
  const auto terminal = Terminal::Size();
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
    if (const auto& workspace = active_view().workspace_editor; workspace && !active_view().directory_editor) {
      const auto heading = workspace->mode == WorkspaceEditor::Mode::New       ? "Session options for new session"
                           : workspace->mode == WorkspaceEditor::Mode::Pending ? "Review additional workspace roots"
                                                                               : "Session options for reopening";
      return {heading, "Submit", "Cancel", WorkspaceEditor::DIRECTORY_FIELD_PREFIX};
    }
    if (active_view().schedule_editor) return {"Schedule prompt", "Schedule prompt", "Cancel"};
    return {"Prompt snippet", "Insert into prompt", "Cancel"};
  };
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
