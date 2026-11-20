#include <algorithm>
#include <format>
#include <ftxui/screen/string.hpp>
#include <ranges>
#include <utility>

#include "tui_app.hpp"

namespace mitten::tui {

using namespace ftxui;

std::string display_text(std::string_view input, bool multiline) {
  std::string output;
  for (const unsigned char byte : input) {
    if (byte == '\n') {
      output += multiline ? '\n' : ' ';
    } else if (byte == '\t') {
      output += "    ";
    } else if (byte >= 32 && byte != 127) {
      output += static_cast<char>(byte);
    }
  }
  return output;
}

std::string fit_tail(std::string text, int width) {
  if (width <= 0) {
    return {};
  }
  if (string_width(text) <= width) {
    return text;
  }

  const auto glyphs = Utf8ToGlyphs(text);
  auto first = glyphs.size();
  int remaining = width - 1;
  while (first > 0) {
    const int glyph_width = string_width(glyphs[first - 1]);
    if (glyph_width > remaining) {
      break;
    }
    remaining -= glyph_width;
    --first;
  }

  std::string shortened = "…";
  for (const auto& glyph : glyphs | std::views::drop(first)) {
    shortened += glyph;
  }
  return shortened;
}

void wrap(std::vector<Row>& rows, std::string_view value, int width, Color color, bool bold, std::string_view prefix) {
  const auto clean = display_text(value);
  const int prefix_width = string_width(prefix);
  const int indent_width = width >= prefix_width + 2 ? prefix_width : 0;
  const std::string indent(indent_width, ' ');
  std::string line(prefix);
  int columns = prefix_width;
  for (const auto part : std::views::split(clean, '\n')) {
    const auto line_text = std::string_view(part);
    for (const auto& glyph : Utf8ToGlyphs(line_text)) {
      const int glyph_width = string_width(glyph);
      if (columns > indent_width && columns + glyph_width > width) {
        rows.push_back({std::exchange(line, indent), color, bold});
        columns = indent_width;
      }
      line += glyph;
      columns += glyph_width;
    }
    rows.push_back({std::exchange(line, indent), color, bold});
    columns = indent_width;
  }
}

int last_page(std::size_t rows, int height) { return std::max(0, static_cast<int>(rows) - height); }

Element render_rows(const std::vector<Row>& rows, int top, int height, int highlight_start, int highlight_end) {
  Elements lines;
  for (int index = top; index < static_cast<int>(rows.size()) && index < top + height; ++index) {
    const auto& row = rows[index];
    auto element = text(row.text) | color(row.color);
    if (row.bold) {
      element = element | bold;
    }
    if (index >= highlight_start && index < highlight_end) {
      element = element | inverted;
    }
    lines.push_back(std::move(element));
  }
  if (top + height >= static_cast<int>(rows.size())) {
    lines.push_back(filler());
  }
  return vbox(std::move(lines)) | size(HEIGHT, EQUAL, height);
}

Element render_menu(const std::vector<Row>& rows, int height, int selected, int selection_height) {
  const int top = std::clamp(selected + selection_height - height, 0, last_page(rows.size(), height));
  return render_rows(rows, top, height, selected, selected < 0 ? -1 : selected + selection_height);
}

std::string Tui::plan_summary() const {
  if (client_.state() != State::Running && client_.state() != State::Cancelling) {
    return {};
  }
  std::size_t total = 0;
  std::size_t done = 0;
  const acp_v1::PlanEntry* current = nullptr;
  bool has_markdown = false;
  for (const auto& plan : client_.plans()) {
    if (const auto* entries = std::get_if<std::vector<acp_v1::PlanEntry>>(&plan.content)) {
      total += entries->size();
      done += std::ranges::count(*entries, "completed", &acp_v1::PlanEntry::status);
      if (const auto first = std::ranges::find(*entries, "in_progress", &acp_v1::PlanEntry::status);
          !current && first != entries->end()) {
        current = &*first;
      }
    } else {
      has_markdown = true;
    }
  }
  if (total == 0) return has_markdown ? "Plan available" : "";
  return std::format("Plan {}/{}{}", done, total, current ? "  " + display_text(current->content, false) : "");
}

Element Tui::render_header(int width, bool attention) const {
  const auto context = "  " + context_label();
  const int status_space = width - string_width(context) - 2;
  const auto status = fit_tail(display_text(client_.status(), false), status_space);
  const int available = std::max(0, status_space - string_width(status));
  auto cwd = display_text(client_.cwd(), false);
  const int agent_width = available - 2 - std::min(string_width(cwd), available / 2);
  const auto agent = fit_tail(display_text(agent_name(), false), agent_width);
  const auto agent_label = agent.empty() ? std::string{} : agent + "  ";
  cwd = fit_tail(std::move(cwd), available - string_width(agent_label));

  return hbox({text(cwd) | bold | color(ACCENT) | flex, text("  " + agent_label),
               text(status) | color(attention ? ATTENTION : ACCENT) | bold, text(context) | color(MUTED)});
}

Element Tui::render_permission(const acp_v1::PermissionRequest& request, int width) {
  std::vector<Row> rows;
  wrap(rows, "Permission request", width, ATTENTION, true);
  wrap(rows, request.tool_call.title.value_or(request.tool_call.tool_call_id), width);
  describe_tool(rows, request.tool_call, width);
  rows.push_back({});

  int start = -1;
  int end = -1;
  for (auto index = 0; index < static_cast<int>(request.options.size()); ++index) {
    const auto& option = request.options[index];
    const int first = static_cast<int>(rows.size());
    wrap(rows, "  " + option.name + " [" + option.kind + "]", width);
    if (permission_choice_ == index) {
      start = first;
      end = static_cast<int>(rows.size());
    }
  }

  permission_bottom_ = last_page(rows.size(), pane_height_);
  if (std::exchange(reveal_choice_, false) && start >= 0) {
    if (start < permission_top_ || end - start > pane_height_) {
      permission_top_ = start;
    } else if (end > permission_top_ + pane_height_) {
      permission_top_ = end - pane_height_;
    }
  }
  permission_top_ = std::clamp(permission_top_, 0, permission_bottom_);
  return render_rows(rows, permission_top_, pane_height_, start, end);
}

Element Tui::render_sessions(int width) const {
  const auto& browser = *session_browser_;
  std::vector<Row> rows;
  if (browser.confirm_delete) {
    const auto& target = browser.entries[browser.selected];
    wrap(rows, "Remove this session from the session list?", width, ATTENTION, true);
    if (target.title) wrap(rows, *target.title, width);
    wrap(rows, "Session  " + target.session_id, width);
    wrap(rows, target.cwd, width, MUTED);
    return render_menu(rows, pane_height_, -1);
  }
  rows.push_back({browser.all ? "Sessions · all directories" : "Sessions · current directory", ACCENT, true});
  if (browser.entries.empty()) {
    rows.push_back({browser.waiting ? "Loading sessions…" : "No sessions found", MUTED});
  }
  const auto& metadata = client_.session_metadata();
  for (const auto& entry : browser.entries) {
    const bool active = entry.session_id == client_.session_id();
    const auto& title = active && metadata.title ? metadata.title : entry.title;
    const auto& timestamp = active && metadata.updated_at ? metadata.updated_at : entry.updated_at;
    rows.push_back({display_text(title && !title->empty() ? *title : entry.session_id, false)});
    auto details = display_text(entry.cwd, false);
    if (timestamp && !timestamp->empty()) details += "  " + display_text(*timestamp, false);
    rows.push_back({fit_tail(std::move(details), width), MUTED});
  }
  const int selected = browser.entries.empty() ? -1 : 1 + browser.selected * 2;
  return render_menu(rows, pane_height_, selected, 2);
}

Element Tui::render_config() const {
  const auto& browser = *config_browser_;
  std::vector<Row> rows;
  if (browser.option) {
    const auto& option = browser.options[*browser.option];
    rows.push_back({display_text(option.name, false), ACCENT, true});
    for (const auto& choice : option.choices) {
      auto name = display_text(choice.name, false);
      if (choice.value == option.current) name += " (current)";
      if (choice.description) name += "  " + display_text(*choice.description, false);
      rows.push_back({std::move(name)});
    }
  } else {
    rows.push_back({"Session settings", ACCENT, true});
    for (const auto& option : browser.options) {
      auto line = display_text(option.name, false);
      const auto selected = std::ranges::find(option.choices, option.current, &acp_v1::ConfigChoice::value);
      if (selected != option.choices.end()) line += "  " + display_text(selected->name, false);
      rows.push_back({std::move(line)});
    }
  }
  return render_menu(rows, pane_height_, browser.selected + 1);
}

Element Tui::render_tools(int width) {
  auto& browser = *tool_browser_;
  const auto tools = transcript_.tools();
  std::vector<Row> rows;
  if (!browser.details) {
    rows.push_back({"Tool calls", ACCENT, true});
    for (const auto* tool : tools) {
      rows.push_back(
          {display_text(tool->status.value_or("pending") + "  " + tool->title.value_or(tool->tool_call_id), false)});
    }
    return render_menu(rows, pane_height_, browser.selected + 1);
  }
  const auto& tool = *tools[browser.selected];
  wrap(rows, tool.title.value_or(tool.tool_call_id), width, ACCENT, true);
  wrap(rows, tool.status.value_or("pending"), width, MUTED);
  describe_tool(rows, tool, width);
  browser.bottom = last_page(rows.size(), pane_height_);
  browser.top = std::clamp(browser.top, 0, browser.bottom);
  return render_rows(rows, browser.top, pane_height_);
}

Element Tui::render() {
  update();
  const auto [columns, lines] = Terminal::Size();
  const int width = std::max(2, columns - 4);
  const auto* permission = client_.permission();
  const auto* url = client_.url_elicitation();
  const auto* editor = active_form_editor();
  const bool modal = permission || url || editor || auth_review_ || session_browser_ || config_browser_ || tool_browser_;
  const bool palette = palette_open_ && !modal;
  const auto matches = modal ? std::vector<CommandSuggestion>{} : palette ? local_suggestions() : agent_suggestions();
  const int draft_height =
      std::clamp(static_cast<int>(std::ranges::count(draft_, '\n')) + 1, 1, std::clamp(lines / 4, 1, 5));
  const int input_height = modal ? 0 : palette ? 1 : draft_height;
  const int matches_height =
      std::min(palette && matches.empty() ? 1 : static_cast<int>(matches.size()), std::clamp(lines / 6, 0, 5));
  const auto summary = modal ? std::string{} : plan_summary();
  pane_height_ = std::max(1, lines - 4 - input_height - matches_height - !summary.empty());
  Elements layout{render_header(width, permission || url || editor || client_.state() == State::Failed)};
  if (!summary.empty()) layout.push_back(text(summary) | color(MUTED));
  layout.push_back(separator());
  layout.push_back(permission         ? render_permission(*permission, width)
                   : url              ? render_url(width, *url)
                   : editor           ? render_form(width, *editor)
                   : auth_review_     ? render_auth_review(width)
                   : session_browser_ ? render_sessions(width)
                   : config_browser_  ? render_config()
                   : tool_browser_    ? render_tools(width)
                                      : transcript_.render(width, pane_height_));
  layout.push_back(separator());
  if (palette) {
    std::vector<Row> rows;
    for (const auto& match : matches) {
      auto label = std::string(match.name);
      if (!match.description.empty()) label += "  " + std::string(match.description);
      rows.push_back({display_text(label, false), MUTED});
    }
    if (rows.empty()) {
      if (snippet_prefix()) {
        const auto message = *snippet_files_ ? "No matching prompt snippets" : snippet_files_->error();
        rows.push_back({display_text(message, false), MUTED});
      } else {
        rows.push_back({"No matching local commands", MUTED});
      }
    }
    if (matches_height > 0) {
      layout.push_back(render_menu(rows, matches_height, matches.empty() ? -1 : palette_selected_));
    }
    layout.push_back(hbox({text("M-x ") | color(ACCENT) | bold, palette_input_->Render() | flex}));
  } else if (!modal) {
    for (int index = 0; index < matches_height; ++index) {
      const auto& match = matches[index];
      const std::string name = "/" + std::string(match.name);
      layout.push_back(hbox({text(display_text(name, false)) | color(ACCENT) | bold,
                             text("  " + display_text(match.description, false)) | color(MUTED) | flex}));
    }
    layout.push_back(hbox({text("› ") | color(ACCENT) | bold, input_->Render() | flex}) |
                     size(HEIGHT, EQUAL, input_height));
  }

  const char* footer = "Enter send · C-g cancel · M-v/C-v scroll · M-x local commands";
  if (permission) {
    footer = "↑/↓ select · Enter confirm · PgUp/PgDn scroll · C-g cancel";
  } else if (url) {
    footer = url_review_.reviewed ? "o open in browser · d decline · Esc cancel · PgUp/PgDn scroll"
                                  : "PgDn review URL · d decline · Esc cancel";
  } else if (editor) {
    switch (editor->mode) {
      case FormEditor::Mode::Review:
        footer = form_editor_ ? "↑/↓ select · Enter edit or submit · Del clear · Esc cancel"
                              : "↑/↓ select · Enter edit or insert · Del clear · Esc cancel";
        break;
      case FormEditor::Mode::Text:
        footer = "Enter keep value · Esc back · C-g cancel";
        break;
      case FormEditor::Mode::Choices:
        footer = "↑/↓ select · Space toggle multiple · Enter keep · Esc back";
        break;
    }
  } else if (auth_review_) {
    footer = auth_review_->reviewed ? "y run sign-in · Esc cancel · PgUp/PgDn scroll"
                                    : "PgDn review sign-in · Esc cancel";
  } else if (session_browser_) {
    if (session_browser_->confirm_delete) {
      footer = "y remove · n/Esc keep";
    } else if (session_browser_->deleting) {
      footer = "Removing session…";
    } else {
      footer = session_browser_->next_cursor ? "↑/↓ select · Enter open · Tab scope · n more · Esc close"
                                             : "↑/↓ select · Enter open · Tab scope · Esc close";
    }
  } else if (config_browser_) {
    footer = "↑/↓ select · Enter confirm · Esc back · C-g close";
  } else if (tool_browser_) {
    footer = tool_browser_->details ? "PgUp/PgDn scroll · Esc back" : "↑/↓ select · Enter inspect · Esc close";
  } else if (palette) {
    footer = "↑/↓ select · Tab complete · Enter run · Esc close";
  } else if (!transcript_.following()) {
    footer = "M-v/C-v scroll · M-> follow · M-x local commands";
  }
  if (ctrl_x_) {
    footer = "C-x · press C-c to exit";
  }
  const auto queued = !modal && !attachments_.empty() ? std::format("{} attached · ", attachments_.size()) : "";
  const bool show_delete = session_browser_ && !session_browser_->confirm_delete && !session_browser_->deleting &&
                           !session_browser_->waiting && !session_browser_->entries.empty() && !permission && !url &&
                           !editor && client_.can_delete_sessions() && !ctrl_x_;
  layout.push_back(text(queued + (show_delete ? "d remove · " : "") + footer) | color(MUTED));
  return hbox({text("  "), vbox(std::move(layout)) | flex, text("  ")});
}

}  // namespace mitten::tui
