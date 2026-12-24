#include <algorithm>
#include <array>
#include <ctime>
#include <format>
#include <iterator>
#include <ranges>
#include <ftxui/screen/string.hpp>
#include <utility>

#include "build_info.hpp"
#include "tui_app.hpp"
#include "tui_quota.hpp"

namespace mitten::tui {

using namespace ftxui;

namespace {

constexpr std::array KEY_HELP{
    CommandSuggestion{"Enter", "Send the prompt"},
    CommandSuggestion{"@", "Mention a file from the prompt"},
    CommandSuggestion{"C-o / C-j / Shift-Enter", "Insert a newline (Shift-Enter depends on your terminal)"},
    CommandSuggestion{"?", "Open help from an empty prompt"},
    CommandSuggestion{"C-a / C-e", "Move to the start or end of the line"},
    CommandSuggestion{"C-b / C-f", "Move by character"},
    CommandSuggestion{"M-b / M-f", "Move by word"},
    CommandSuggestion{"Up / Down", "Move by line"},
    CommandSuggestion{"C-p / C-n", "Recall older or newer prompts from the first line"},
    CommandSuggestion{"C-h / C-d", "Delete before or after the cursor"},
    CommandSuggestion{"C-k / C-y", "Cut to the end of the line or paste the last cut"},
    CommandSuggestion{"Page Up / Page Down", "Scroll the focused view"},
    CommandSuggestion{"M->", "Follow new output"},
    CommandSuggestion{"M-x", "Open local commands"},
    CommandSuggestion{"Tab", "Complete a command or attachment path"},
};

constexpr std::array SWITCHER_KEY_HELP{
    CommandSuggestion{"C-p / C-n", "Select a row (also Up / Down)"},
    CommandSuggestion{"M-p / M-v", "Page up or down (also Page Up / Page Down)"},
    CommandSuggestion{"Enter", "Open the selected row"},
    CommandSuggestion{"n", "Start a new session"},
    CommandSuggestion{"C-d", "Close the selected open session and keep its history"},
    CommandSuggestion{"D", "Review deletion of the selected saved session, then press y to confirm"},
    CommandSuggestion{"r", "Rename the selected session"},
    CommandSuggestion{"e / Shift-Enter", "Review session options before opening"},
    CommandSuggestion{"Tab", "Toggle current or all directories"},
    CommandSuggestion{"Escape", "Leave search or close the switcher"},
};

constexpr std::array VI_KEY_HELP{
    CommandSuggestion{"Escape / i a I A o O", "Enter Normal mode / return to Insert mode"},
    CommandSuggestion{"h j k l w b e ge 0 ^ $", "Move in the draft, with W B E for space-separated words"},
    CommandSuggestion{"f F t T ; , % { }", "Find a character, a matching bracket or a paragraph"},
    CommandSuggestion{"d c y + motion", "Delete, change or yank. Add i or a with w \" ' ` ( [ { < or p for objects"},
    CommandSuggestion{"x X D C s S J r ~ p P", "Edit characters and lines, or put the last cut"},
    CommandSuggestion{"u / C-r / .", "Undo / redo / repeat the last change"},
    CommandSuggestion{"v V", "Select characters or lines"},
    CommandSuggestion{"j k", "Past the last or first line, recall newer or older prompts"},
    CommandSuggestion{"C-u C-d C-b C-f C-y C-e", "Scroll by half a page, a page or a line"},
    CommandSuggestion{"gg G", "Go to the first or last line, or scroll the conversation from a single-line draft"},
    CommandSuggestion{"/ ? n N", "Search the conversation"},
    CommandSuggestion{":", "Open local commands. q, ls, bd, enew and h are short names"},
    CommandSuggestion{"za zR zM", "Select a heading, or expand or collapse all details"},
    CommandSuggestion{"gx", "Browse links"},
    CommandSuggestion{"ZZ", "Quit"},
    CommandSuggestion{"Other views", "j k gg G C-u C-d C-b C-f move, / searches sessions, d closes one, q goes back"},
};

// Copy renders rows at this width so that values such as paths and session IDs are not split across lines.
constexpr int COPY_WIDTH = 1 << 20;
constexpr int FIELD_LABEL_WIDTH = 19;

void help_row(std::vector<Row>& rows, std::string label, std::string_view description, int width, int indent,
              bool summarize = false) {
  const int label_width = string_width(label);
  std::size_t command_bytes = 0;
  if (label_width >= indent || width - indent < 12) {
    rows.push_back({fit_head(std::move(label), width), StyleRole::Plain, true});
    label.clear();
    indent = std::min(2, width - 1);
  } else {
    command_bytes = label.size();
  }
  label.append(indent - string_width(label), ' ');
  const auto first_row = rows.size();
  if (summarize) {
    rows.push_back({label + fit_head(display_text(description, false), width - indent), StyleRole::HintDescription});
  } else {
    wrap(rows, description, width, StyleRole::HintDescription, label);
  }
  if (command_bytes > 0 && first_row < rows.size()) {
    const auto span_length = std::min(command_bytes, rows[first_row].text.size());
    if (span_length > 0) rows[first_row].spans.push_back({0, span_length, StyleRole::HelpCommand});
  }
}

// Shows a labeled value with continuation rows aligned after the label, or below the label on narrow screens.
void field_row(std::vector<Row>& rows, std::string_view label, std::string_view value, int width) {
  if (value.empty()) return;
  const auto clean = display_text(value, false);
  if (width < FIELD_LABEL_WIDTH + 24) {
    rows.push_back({std::string(label), StyleRole::Secondary});
    wrap(rows, clean, width, StyleRole::Plain, "  ");
    return;
  }
  std::string prefix(label);
  prefix.append(std::max(2, FIELD_LABEL_WIDTH - string_width(prefix)), ' ');
  const auto first = rows.size();
  wrap(rows, clean, width, StyleRole::Plain, prefix);
  if (first < rows.size()) rows[first].spans.push_back({0, label.size(), StyleRole::Secondary});
}

// Shows a free-form value below its label. The screen preview is limited to a few rows so that a long prompt leaves
// room for the other fields, and only the clipped text is wrapped. A copy keeps the full value and its line breaks.
void preview_row(std::vector<Row>& rows, std::string_view label, std::string_view value, int width, bool copy) {
  constexpr std::size_t PREVIEW_ROWS = 3;
  constexpr std::string_view INDENT = "  ";
  rows.push_back({std::string(label), StyleRole::Secondary});
  if (copy) {
    for (const auto line : std::views::split(value, '\n'))
      rows.push_back({.text = std::string(INDENT) + std::string(std::string_view(line)), .verbatim = true});
    return;
  }
  const int text_width = std::max(1, width - static_cast<int>(INDENT.size()));
  std::vector<Row> preview;
  wrap(preview, fit_head(display_text(value, false), text_width * static_cast<int>(PREVIEW_ROWS)), width,
       StyleRole::Plain, INDENT);
  // Wide characters can leave cells unused at row ends, so the clipped text may still need another row.
  if (preview.size() > PREVIEW_ROWS) {
    // Joining the next row makes the last kept row overflow, so fit_head marks the omission with an ellipsis.
    preview[PREVIEW_ROWS - 1].text = fit_head(preview[PREVIEW_ROWS - 1].text + preview[PREVIEW_ROWS].text, width);
    preview.resize(PREVIEW_ROWS);
  }
  std::ranges::move(preview, std::back_inserter(rows));
}

std::string config_value(const acp::ConfigOption& option) {
  const auto choice = std::ranges::find(option.choices, option.current, &acp::ConfigChoice::value);
  if (choice != option.choices.end() && !choice->name.empty()) return choice->name;
  if (const auto* value = std::get_if<std::string>(&option.current)) return *value;
  if (const auto* value = std::get_if<bool>(&option.current)) return *value ? "On" : "Off";
  return {};
}

std::string copy_text(const std::vector<Row>& rows) {
  std::string text;
  for (const auto& row : rows) {
    // npos + 1 wraps to zero, so a row of spaces copies as an empty line.
    const auto end = row.verbatim ? row.text.size() : row.text.find_last_not_of(' ') + 1;
    text.append(row.text, 0, end);
    text += '\n';
  }
  while (text.ends_with('\n')) text.pop_back();
  return text;
}

}  // namespace

void Tui::open_information(InformationView::Kind kind) { information_view_ = InformationView{.kind = kind}; }

std::string Tui::agent_display_name() const {
  const auto agent = active_session().agent_label();
  return display_text(agent.empty() ? command_.preset_name.value_or(agent_name()) : std::string(agent), false);
}

void Tui::append_help_rows(std::vector<Row>& rows, int width, bool agent_commands) const {
  if (agent_commands) {
    rows.push_back({"Agent commands", StyleRole::Heading});
    if (active_session().commands().empty())
      rows.push_back({"The agent has not advertised any commands.", StyleRole::Secondary});
    const int indent = std::min(24, width / 2);
    for (const auto& command : active_session().commands()) {
      if (command.name.empty()) continue;
      auto name = "/" + display_text(command.name, false);
      if (command.input && !command.input->hint.empty()) name += " " + display_text(command.input->hint, false);
      help_row(rows, std::move(name), command.description, width, indent, true);
    }
    return;
  }
  const int indent = std::min(18, width / 2);
  rows.push_back({"Local commands (M-x)", StyleRole::Heading});
  for (const auto& command : LOCAL_COMMANDS) {
    help_row(rows, std::string(command.name), command.description, width, indent);
  }
  rows.push_back({});
  rows.push_back({"Keybindings", StyleRole::Heading});
  for (const auto& [sequence, command] : keybindings_) {
    if (command == ESCAPE_BINDING) {
      help_row(rows, sequence, "Go back or close the active view", width, indent);
    } else if (const auto context = std::ranges::find(CONTEXT_BINDINGS, command, &ContextBinding::action);
               context != CONTEXT_BINDINGS.end()) {
      help_row(rows, sequence, context->description, width, indent);
    } else {
      const LocalCommandQuery query(command);
      const auto description = query.argument.empty() ? std::string(find_local_command(query.name)->description)
                                                      : "Run " + display_text(command, false);
      help_row(rows, sequence, description, width, indent);
    }
  }
  for (const auto& entry : KEY_HELP) {
    help_row(rows, std::string(entry.name), entry.description, width, indent);
  }
  rows.push_back({});
  if (settings_.vi_mode) {
    rows.push_back({"Vi Normal mode", StyleRole::Heading});
    for (const auto& entry : VI_KEY_HELP) {
      help_row(rows, std::string(entry.name), entry.description, width, std::min(26, width / 2));
    }
    rows.push_back({});
  }
  rows.push_back({"Session switcher", StyleRole::Heading});
  for (const auto& entry : SWITCHER_KEY_HELP) {
    help_row(rows, std::string(entry.name), entry.description, width, indent);
  }
}

void Tui::append_status_rows(std::vector<Row>& rows, int width, bool copy) const {
  const auto& session = active_session();
  const auto& metadata = session.session_metadata();
  rows.push_back({"Session", StyleRole::Heading});
  if (metadata.title) field_row(rows, "Title", *metadata.title, width);
  // This is the directory Mitten configured for the session. Agents do not report their internal working directory.
  field_row(rows, "Session directory", session.cwd(), width);
  field_row(rows, "Git branch", git_branch_status_.branch(), width);
  field_row(rows, "Agent", agent_display_name(), width);
  for (const auto& option : session.config_options()) {
    field_row(rows, option.name.empty() ? option.id : option.name, config_value(option), width);
  }
  field_row(rows, "State", session.status(), width);
  if (const auto& usage = session.context_usage()) {
    const auto count = [](const auto& value) { return value ? std::to_string(*value) : std::string{"?"}; };
    const auto tokens = std::format("{}/{} tokens", count(usage->used), count(usage->size));
    const auto rate = usage->percent();
    field_row(rows, "Context", rate ? std::format("{:.0f}% ({})", *rate, tokens) : tokens, width);
  }
  if (const auto& cost = session.session_cost()) {
    field_row(rows, "Session cost", std::format("{} {}", cost->amount, cost->currency), width);
  }
  if (metadata.updated_at) field_row(rows, "Updated", *metadata.updated_at, width);
  if (const auto* scheduled = prompt_schedule_.find(active_handle_))
    field_row(rows, "Scheduled prompt", schedule_time_label(scheduled->at), width);

  rows.emplace_back();
  rows.push_back({"Conversation", StyleRole::Heading});
  // Summarize only the transcript already in memory. A restored session shows what the agent replayed.
  if (const auto prompts = active_view().user_prompts(); !prompts.first) {
    rows.push_back({"No prompts in the available transcript.", StyleRole::Secondary});
  } else if (prompts.first == prompts.last) {
    preview_row(rows, "Prompt", prompts.first->text, width, copy);
  } else {
    preview_row(rows, "First prompt", prompts.first->text, width, copy);
    preview_row(rows, "Last prompt", prompts.last->text, width, copy);
  }

  rows.emplace_back();
  rows.push_back({"Identifiers", StyleRole::Heading});
  field_row(rows, "Session ID", session.session_id(), width);
  field_row(rows, "Protocol", std::format("ACP v{}", session.protocol_version()), width);
}

void Tui::append_plan_rows(std::vector<Row>& rows, int width) const {
  const auto& plans = active_session().plans();
  if (plans.empty()) {
    rows.push_back({"The agent has not reported a plan.", StyleRole::Secondary});
    return;
  }
  for (const auto& plan : plans) {
    if (!rows.empty()) rows.emplace_back();
    if (!plan.id.empty()) wrap(rows, "Plan " + plan.id, width, StyleRole::Heading);
    if (const auto* entries = std::get_if<std::vector<acp::PlanEntry>>(&plan.content)) {
      for (const auto& entry : *entries) {
        const auto prefix = "[" + display_text(entry.status, false) + "] ";
        wrap(rows, entry.content, width, StyleRole::Plain, prefix);
      }
    } else {
      const auto& markdown = std::get<acp::PlanMarkdown>(plan.content);
      if (markdown.path) wrap(rows, *markdown.path, width, StyleRole::Secondary);
      wrap(rows, markdown.content, width);
    }
  }
}

void Tui::append_unanswered_prompt_rows(std::vector<Row>& rows, int width) const {
  const auto& prompts = active_session().unanswered_prompts();
  if (prompts.empty()) {
    rows.push_back({"No unanswered prompts.", StyleRole::Secondary});
    return;
  }
  for (const auto& prompt : prompts) {
    if (!rows.empty()) rows.emplace_back();
    wrap(rows, std::format("{}  Session {}", prompt.number, prompt.session_id), width, StyleRole::Heading);
    wrap(rows, prompt.text, width, StyleRole::Plain, "  ");
  }
  rows.emplace_back();
  if (active_session().state() == State::Failed) {
    wrap(rows, "Use M-x reopen-session to reconnect.", width, StyleRole::Secondary);
  }
  wrap(rows,
       "Use M-x retry-prompt NUMBER in its original session. "
       "If the agent forgot the original key, it may run the prompt again.",
       width, StyleRole::Secondary);
}

std::vector<Row> Tui::information_rows(ViewSurface surface, int width, bool copy) {
  std::vector<Row> rows;
  if (surface == ViewSurface::QuitConfirmation) {
    append_quit_confirmation_rows(rows, width);
    return rows;
  }
  switch (information_view_->kind) {
    case InformationView::Kind::Help:
    case InformationView::Kind::AgentCommands:
      append_help_rows(rows, width, information_view_->kind == InformationView::Kind::AgentCommands);
      break;
    case InformationView::Kind::Debug:
      append_debug_rows(rows, width);
      break;
    case InformationView::Kind::BuildInfo:
      wrap(rows, build_info(), width);
      break;
    case InformationView::Kind::Status:
      append_status_rows(rows, width, copy);
      break;
    case InformationView::Kind::Plan:
      append_plan_rows(rows, width);
      break;
    case InformationView::Kind::Quota:
      append_quota_rows(rows, active_session().quota(), width, std::time(nullptr));
      break;
    case InformationView::Kind::UnansweredPrompts:
      append_unanswered_prompt_rows(rows, width);
      break;
  }
  return rows;
}

std::string Tui::information_title(ViewSurface surface) const {
  if (surface == ViewSurface::QuitConfirmation) return "Quit Mitten";
  switch (information_view_->kind) {
    case InformationView::Kind::Help:
      return "Help";
    case InformationView::Kind::AgentCommands:
      return "Agent commands";
    case InformationView::Kind::Debug:
      return "Debug info";
    case InformationView::Kind::BuildInfo:
      return "Build info";
    case InformationView::Kind::Status:
      return "Session status";
    case InformationView::Kind::Plan:
      return "Plan";
    case InformationView::Kind::Quota:
      return "Account quota";
    case InformationView::Kind::UnansweredPrompts:
      return "Unanswered prompts";
  }
  std::unreachable();
}

Element Tui::render_information(ViewSurface surface, int width, int& height) {
  // A window needs two border rows and columns. Very small terminals show the content without the border.
  // Debug info keeps its full-screen diagnostic layout so that every row stays available.
  const bool bordered = surface != ViewSurface::Debug && height >= 3 && width >= 8;
  const int border = bordered ? 2 : 0;
  const int padding = bordered ? 1 : 0;
  const int inner_width = width - border - 2 * padding;
  const auto rows = information_rows(surface, inner_width);
  height = std::min(height, std::max(1, static_cast<int>(rows.size())) + border);
  const int inner_height = height - border;
  pane_height_ = std::max(1, inner_height);
  int top = 0;
  if (surface != ViewSurface::QuitConfirmation) {
    auto& view = *information_view_;
    view.bottom = last_page(rows.size(), inner_height);
    view.top = std::clamp(view.top, 0, view.bottom);
    top = view.top;
  }
  auto body = render_rows(rows, top, inner_height);
  if (!bordered) return body;
  const auto title = fit_head(" " + information_title(surface) + " ", inner_width);
  return window(text(title) | bold,
                hbox({text(" "), std::move(body) | flex, text(" ")}) | size(HEIGHT, EQUAL, inner_height));
}

void Tui::handle_information(const Event& event, int scroll) {
  auto& view = *information_view_;
  const bool help = view.kind == InformationView::Kind::Help || view.kind == InformationView::Kind::AgentCommands;
  if (event == Event::Escape || event == Event::CtrlC) {
    information_view_.reset();
  } else if (event == Event::Tab && help) {
    open_information(view.kind == InformationView::Kind::Help ? InformationView::Kind::AgentCommands : InformationView::Kind::Help);
  } else if (event == Event::Character('w') || event == Event::AltW) {
    copy_transcript_text(copy_text(information_rows(ViewSurface::Information, COPY_WIDTH, true)), "Copied information");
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

}  // namespace mitten::tui
