#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <format>
#include <ftxui/component/component.hpp>
#include <ranges>
#include <system_error>
#include <thread>
#include <utility>

#include "tui_app.hpp"

extern char** environ;

namespace mitten::tui {

using namespace ftxui;

namespace {

std::expected<void, std::string> open_browser(std::span<const std::string> opener, std::string url) {
#if defined(__APPLE__)
  constexpr auto DEFAULT_OPENER = "/usr/bin/open";
#else
  constexpr auto DEFAULT_OPENER = "/usr/bin/xdg-open";
#endif
  std::vector<std::string> command(opener.begin(), opener.end());
  if (command.empty()) command.emplace_back(DEFAULT_OPENER);
  command.push_back(std::move(url));
  std::vector<char*> args;
  args.reserve(command.size() + 1);
  for (auto& arg : command) args.push_back(arg.data());
  args.push_back(nullptr);

  posix_spawn_file_actions_t files;
  if (const auto error = posix_spawn_file_actions_init(&files)) {
    return std::unexpected("Could not prepare the browser launcher: " + std::generic_category().message(error));
  }
  int error = 0;
  for (const int fd : {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO}) {
    error = posix_spawn_file_actions_addopen(&files, fd, "/dev/null", fd == STDIN_FILENO ? O_RDONLY : O_WRONLY, 0);
    if (error) break;
  }
  pid_t pid{};
  if (!error) error = posix_spawnp(&pid, args.front(), &files, nullptr, args.data(), environ);
  posix_spawn_file_actions_destroy(&files);
  if (error) return std::unexpected("Could not start the browser launcher: " + std::generic_category().message(error));

  // Desktop launchers can stay alive while the browser runs.
  std::thread([pid] {
    while (waitpid(pid, nullptr, 0) == -1 && errno == EINTR) {
    }
  }).detach();
  return {};
}

std::string form_value_label(const FormField& field, const FormValue& value) {
  const auto choice_label = [&](const std::string& item) {
    const auto found = std::ranges::find(field.choices, item, &acp_v1::FormChoice::value);
    return found == field.choices.end() ? item : found->title;
  };
  if (const auto* text = std::get_if<std::string>(&value)) return choice_label(*text);
  if (const auto* integer = std::get_if<std::int64_t>(&value)) return std::to_string(*integer);
  if (const auto* number = std::get_if<double>(&value)) return std::format("{}", *number);
  if (const auto* boolean = std::get_if<bool>(&value)) return *boolean ? "Yes" : "No";
  std::string result;
  for (const auto& choice : std::get<std::vector<std::string>>(value)) {
    if (!result.empty()) result += ", ";
    result += choice_label(choice);
  }
  return result.empty() ? "None" : result;
}

}  // namespace

Tui::FormEditor::FormEditor(const ElicitationForm& form) {
  input = Input(&text, "Enter a value", text_input_options(cursor));
  for (const auto& field : form.fields) {
    if (field.initial) values.emplace(field.name, *field.initial);
  }
}

void Tui::store_form_value(FormEditor& editor, const FormField& field, FormValue value) {
  if (!acp_v1::valid_form_value(field, value)) {
    editor.error = "Check the value for " + field.title;
    return;
  }
  editor.values.insert_or_assign(field.name, std::move(value));
  editor.mode = FormEditor::Mode::Review;
  editor.error.clear();
  if (auto& workspace = active_view().workspace_editor;
      workspace && &editor == &workspace->editor && &field == &workspace->form.fields.back() &&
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
    if (event == Event::Character(' ')) {
      if (std::erase(editor.checked, choice.value) == 0) editor.checked.push_back(choice.value);
    } else if (event == Event::Return) {
      store_form_value(editor, field, editor.checked);
    }
  }
}

Tui::FormEditor* Tui::active_form_editor() {
  if (auto* interaction = interaction_view(); interaction && interaction->form_editor) {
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
    const auto expanded = expand_prompt_snippet(active_view().snippet_editor->snippet, editor.values);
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
    editor.values.erase(field.name);
    editor.error.clear();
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

void Tui::handle_url(const Event& event, const acp_v1::UrlElicitation& request) {
  const auto page = std::max(1, pane_height_ - 1);
  auto& review = interaction_view()->url_review;
  if (event == Event::PageUp) review.top = std::max(0, review.top - page);
  if (event == Event::PageDown) review.top = std::min(review.bottom, review.top + page);
  std::optional<FormAction> action;
  if (event == Event::Escape || event == Event::CtrlC) {
    action = FormAction::Cancel;
  } else if (event == Event::Character('d')) {
    action = FormAction::Decline;
  } else if (event == Event::Character('o') && review.reviewed) {
    if (const auto result = open_browser(settings_.open_url_command, request.url); !result) {
      review.error = result.error();
      return;
    }
    action = FormAction::Accept;
  }
  if (action) {
    if (const auto result = answer_elicitation(*action, std::nullopt); !result) review.error = result.error();
  }
}

Element Tui::render_url(int width, const acp_v1::UrlElicitation& request) {
  auto& interaction = *interaction_view();
  std::vector<Row> rows;
  wrap(rows, "Browser request from " + agent_name(*interaction.snapshot), width, ACCENT, true);
  wrap(rows, request.message, width);
  wrap(rows, request.host, width, ACCENT, true, "Host  ");
  wrap(rows, request.url, width, Color::Default, false, "URL   ");
  if (request.url.starts_with("http://")) wrap(rows, "This URL uses unencrypted HTTP.", width, ATTENTION);
  auto host = request.host;
  std::ranges::transform(host, host.begin(), [](unsigned char c) { return std::tolower(c); });
  if (host.starts_with("xn--") || host.contains(".xn--")) {
    wrap(rows, "This hostname contains Punycode. Check the destination carefully.", width, ATTENTION);
  }
  auto& review = interaction.url_review;
  const auto height = std::max(1, pane_height_ - !review.error.empty());
  review.bottom = last_page(rows.size(), height);
  review.top = std::clamp(review.top, 0, review.bottom);
  review.reviewed = review.reviewed || review.top == review.bottom;
  Elements layout{render_rows(rows, review.top, height)};
  if (!review.error.empty()) layout.push_back(text(display_text(review.error, false)) | color(ATTENTION));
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
    wrap(rows, form.message, width, ACCENT, true);
  } else {
    wrap(rows, snippet ? "Prompt snippet" : "Question from " + agent_name(*interaction->snapshot), width, ACCENT, true);
    wrap(rows, form.message, width);
  }
  int selection = static_cast<int>(rows.size());
  const bool editing_text = editor.mode == FormEditor::Mode::Text;
  if (editor.mode == FormEditor::Mode::Review) {
    selection += editor.selected;
    for (const auto& field : form.fields) {
      const auto value = editor.values.find(field.name);
      const auto label = display_text(field.title, false) + (field.required ? " (required)" : "");
      const auto response = value == editor.values.end() ? "—" : form_value_label(field, value->second);
      rows.push_back({label + "  " + display_text(response, false)});
    }
    rows.push_back({workspace ? "Submit" : snippet ? "Insert into prompt" : "Submit answer", ACCENT});
    rows.push_back({agent_form ? "Decline" : "Cancel", ATTENTION});
  } else {
    const auto& field = form.fields[editor.selected];
    wrap(rows, field.title, width, ACCENT, true);
    if (!field.description.empty()) wrap(rows, field.description, width, MUTED);
    if (field.format) wrap(rows, "Format  " + *field.format, width, MUTED);
    selection = static_cast<int>(rows.size()) + editor.choice;
    for (const auto& choice : field.choices) {
      const auto prefix = field.type == FormField::Type::MultiSelect
                              ? (std::ranges::contains(editor.checked, choice.value) ? "[x] " : "[ ] ")
                              : "";
      rows.push_back({prefix + display_text(choice.title, false)});
    }
  }
  const bool error = !editor.error.empty() && pane_height_ > editing_text;
  const auto height = pane_height_ - editing_text - error;
  Elements layout;
  if (height > 0) layout.push_back(render_menu(rows, height, selection));
  if (editing_text) {
    layout.push_back(hbox({text("› ") | color(ACCENT), editor.input->Render() | flex}) | size(HEIGHT, EQUAL, 1));
  }
  if (error) layout.push_back(text(display_text(editor.error, false)) | color(ATTENTION));
  return vbox(std::move(layout));
}

}  // namespace mitten::tui
