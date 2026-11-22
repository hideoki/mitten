#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <format>
#include <ftxui/screen/string.hpp>
#include <ftxui/screen/terminal.hpp>
#include <iostream>
#include <ranges>
#include <span>
#include <utility>

#include "tui_app.hpp"
#include "working_directory.hpp"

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

std::string fit_head(std::string text, int width) {
  if (width <= 0) return {};
  if (string_width(text) <= width) return text;
  std::string shortened;
  int remaining = width - 1;
  for (const auto& glyph : Utf8ToGlyphs(text)) {
    const int glyph_width = string_width(glyph);
    if (glyph_width > remaining) break;
    remaining -= glyph_width;
    shortened += glyph;
  }
  return shortened + "…";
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

namespace {

std::string config_label(const std::vector<acp_v1::ConfigOption>& options, std::string_view category,
                         std::string_view alternate_id = {}) {
  auto option = std::ranges::find_if(options, [&](const auto& entry) { return entry.category == category; });
  if (option == options.end()) {
    option = std::ranges::find_if(options, [&](const auto& entry) {
      return !entry.category && (entry.id == category || entry.id == alternate_id);
    });
  }
  if (option == options.end()) return {};
  const auto* value = std::get_if<std::string>(&option->current);
  if (!value) return {};
  const auto choice = std::ranges::find(option->choices, option->current, &acp_v1::ConfigChoice::value);
  return display_text(choice != option->choices.end() && !choice->name.empty() ? choice->name : *value, false);
}

std::string fit_directory(std::string directory, const std::string& branch, int width) {
  std::string suffix;
  if (!branch.empty() && width >= 8) {
    const int directory_space = std::min(string_width(directory), width / 2);
    suffix = " [" + fit_head(branch, width - directory_space - 3) + "]";
    width -= string_width(suffix);
  }
  if (directory.starts_with("~/") && width >= 5 && string_width(directory) > width) {
    return "~/" + fit_tail(directory.substr(2), width - 2) + suffix;
  }
  return fit_tail(std::move(directory), width) + suffix;
}

std::span<const std::string_view> spinner_frames(SpinnerType type) {
  static constexpr std::array<std::string_view, 10> BRAILLE{"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
  static constexpr std::array<std::string_view, 4> LINE{"|", "/", "-", "\\"};
  static constexpr std::array<std::string_view, 4> CIRCLE{"◐", "◓", "◑", "◒"};
  switch (type) {
    case SpinnerType::Braille:
      return BRAILLE;
    case SpinnerType::Line:
      return LINE;
    case SpinnerType::Circle:
      return CIRCLE;
  }
  return BRAILLE;
}

std::string_view spinner_frame(SpinnerType type) {
  const auto frames = spinner_frames(type);
  const auto tick = std::chrono::steady_clock::now().time_since_epoch() / SPINNER_INTERVAL;
  return frames[tick % frames.size()];
}

Element style_status_line(Element line, bool use_colors) {
  if (!use_colors) return line | inverted;
  return line | color(Color::RGB(28, 28, 28)) | bgcolor(Color::RGB(238, 238, 238));
}

}  // namespace

void Tui::draw_spinner() {
  if (!animate_status_) return;
  const auto frame = spinner_frame(settings_.spinner_type);
  if (frame == drawn_spinner_ || spinner_box_.IsEmpty()) return;
  const auto [columns, lines] = Terminal::Size();
  if (columns != screen_.dimx() || lines != screen_.dimy() || !screen_.GetSelection().empty()) return;

  Screen glyph(string_width(frame), 1);
  Render(glyph, style_status_line(text(std::string(frame)), Terminal::ColorSupport() >= Terminal::Palette256));
  // Save and restore the terminal cursor around the single-cell update.
  std::cout << std::format("\0337\033[{};{}H{}\0338", spinner_box_.y_min + 1, spinner_box_.x_min + 1, glyph.ToString())
            << std::flush;
  drawn_spinner_ = frame;
}

Element Tui::render_status_line(int width, int margin, bool attention) {
  const bool use_colors = Terminal::ColorSupport() >= Terminal::Palette256;
  const auto state = client_.state();
  const bool waiting_for_user = client_.permission() || client_.url_elicitation() || client_.form();
  const bool animated = width >= 3 && !waiting_for_user && (state == State::Running || state == State::Cancelling);
  animate_status_ = animated;
  auto status = waiting_for_user ? "Action required" : display_text(client_.status(), false);
  drawn_spinner_ = animated ? spinner_frame(settings_.spinner_type) : std::string_view{};
  const std::string spinner = animated ? std::string(drawn_spinner_) + ' ' : std::string{};

  const auto context = context_label();
  const int status_space = width - string_width(spinner);
  const int context_width = string_width(context) + 2;
  const bool show_context = status_space >= context_width + std::min(8, string_width(status));
  const int available = status_space - (show_context ? context_width : 0);
  status = fit_head(std::move(status), std::min(28, available));

  Elements bar{text(spinner) | reflect(spinner_box_)};
  if (const int details_space = available - string_width(status) - 2; details_space >= 4) {
    const auto& options = client_.config_options();
    auto model = config_label(options, "model");
    const auto effort = config_label(options, "thought_level", "reasoning_effort");
    if (model.empty()) model = display_text(agent_name(), false);

    const auto* home = std::getenv("HOME");
    auto cwd = display_text(abbreviate_home(client_.cwd(), home ? home : ""), false);
    const auto branch = display_text(git_branch(client_.cwd()), false);
    const int directory_width = string_width(cwd) + (branch.empty() ? 0 : string_width(branch) + 3);
    const int directory_reserve = details_space >= 9 ? std::min(directory_width, (details_space - 3) / 2) : 0;
    const int settings_space = details_space - directory_reserve - (directory_reserve > 0 ? 3 : 0);
    const int effort_space = settings_space >= 8 ? std::min(string_width(effort), settings_space / 3) : 0;
    auto settings = fit_head(std::move(model), settings_space - (effort_space > 0 ? effort_space + 3 : 0));
    if (effort_space > 0) settings += " · " + fit_head(effort, effort_space);
    const int separator_width = settings.empty() ? 0 : 3;
    const auto directory =
        fit_directory(std::move(cwd), branch, details_space - string_width(settings) - separator_width);
    if (!settings.empty()) {
      bar.push_back(text(settings) | color(use_colors ? Color::RGB(0, 95, 135) : Color::Default));
    }
    if (!directory.empty()) {
      if (separator_width > 0) bar.push_back(text(" · "));
      bar.push_back(text(directory) | color(use_colors ? Color::RGB(0, 95, 0) : Color::Default));
    }
  }

  bar.push_back(filler());
  auto status_text = text(status) | bold;
  if (attention && use_colors) status_text |= color(Color::RGB(135, 0, 0));
  bar.push_back(std::move(status_text));
  if (show_context) bar.push_back(text("  " + context));

  const std::string padding(margin, ' ');
  return style_status_line(hbox({text(padding), hbox(std::move(bar)) | xflex, text(padding)}), use_colors);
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

std::vector<acp_v1::ActivityId> Tui::tool_choices() const {
  if (!tool_browser_->background_only) return transcript_.tools();
  return client_.background().value_or(std::vector<acp_v1::ActivityId>{});
}

Element Tui::render_tools(int width) {
  auto& browser = *tool_browser_;
  std::vector<Row> rows;
  const auto* tool = browser.details ? transcript_.tool(*browser.details) : nullptr;
  if (!tool) {
    browser.details.reset();
    const auto tools = tool_choices();
    rows.push_back({browser.background_only ? "Background work" : "Tool calls", ACCENT, true});
    if (tools.empty()) {
      browser.selection.reset();
      const auto message = !browser.background_only ? "No tool calls in this conversation."
                           : client_.background()   ? "No background work."
                                                    : "The agent has not reported background work.";
      rows.push_back({message, MUTED});
      return render_rows(rows, 0, pane_height_);
    }
    if (browser.selection) {
      const auto selected = std::ranges::find(tools, *browser.selection);
      if (selected != tools.end()) browser.selected = static_cast<int>(selected - tools.begin());
    }
    browser.selected = std::clamp(browser.selected, 0, static_cast<int>(tools.size()) - 1);
    browser.selection = tools[browser.selected];
    for (const auto& id : tools) {
      const auto* entry = transcript_.tool(id);
      auto label = std::string(activity_label(id.kind));
      if (entry) label += " · " + activity_status(*entry) + " · " + entry->title.value_or(id.id);
      else label += " · " + id.id;
      rows.push_back({display_text(label, false)});
    }
    return render_menu(rows, pane_height_, browser.selected + 1);
  }
  wrap(rows, tool->title.value_or(tool->tool_call_id), width, ACCENT, true);
  wrap(rows, activity_status(*tool), width, MUTED);
  describe_tool(rows, *tool, width);
  browser.bottom = last_page(rows.size(), pane_height_);
  browser.top = std::clamp(browser.top, 0, browser.bottom);
  return render_rows(rows, browser.top, pane_height_);
}

Element Tui::render() {
  update();
  const auto [columns, lines] = Terminal::Size();
  const int margin = columns >= 60 ? 2 : 0;
  const int width = std::max(1, columns - 2 * margin);
  const auto* permission = client_.permission();
  const auto* url = client_.url_elicitation();
  const auto* editor = active_form_editor();
  const bool modal = permission || url || editor || auth_review_ || session_browser_ || config_browser_ ||
                     tool_browser_ || link_browser_ || help_view_;
  const bool palette = palette_open_ && !modal;
  const auto matches = modal ? std::vector<CommandSuggestion>{} : palette ? local_suggestions() : agent_suggestions();
  const int draft_height =
      std::clamp(static_cast<int>(std::ranges::count(draft_, '\n')) + 1, 1, std::clamp(lines / 4, 1, 5));
  const auto hint = view_hint(palette);
  const int input_height = modal || lines < 3 ? 0 : palette ? 1 : draft_height;
  const int hint_height = !hint.empty() && lines > input_height + 2 ? 1 : 0;
  const int divider_height = input_height > 0 && lines > input_height + hint_height + 2 ? 1 : 0;
  const int matches_height =
      std::min(palette && matches.empty() ? 1 : static_cast<int>(matches.size()),
               std::clamp(lines - input_height - hint_height - divider_height - 2, 0, std::min(lines / 6, 5)));
  pane_height_ = std::max(1, lines - 1 - input_height - matches_height - hint_height - divider_height);
  Elements layout;
  if (lines > 1) {
    layout.push_back(permission         ? render_permission(*permission, width)
                     : url              ? render_url(width, *url)
                     : editor           ? render_form(width, *editor)
                     : auth_review_     ? render_auth_review(width)
                     : session_browser_ ? render_sessions(width)
                     : config_browser_  ? render_config()
                     : tool_browser_    ? render_tools(width)
                     : link_browser_    ? render_links(width)
                     : help_view_       ? render_help(width)
                     : welcome_         ? render_welcome(width)
                                        : transcript_.render(width, pane_height_));
  }
  if (divider_height) layout.push_back(separator());
  if (hint_height) layout.push_back(text(fit_head(hint, width)) | color(MUTED));
  if (palette && input_height) {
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
  } else if (input_height) {
    for (int index = 0; index < matches_height; ++index) {
      const auto& match = matches[index];
      const std::string name = "/" + std::string(match.name);
      layout.push_back(hbox({text(display_text(name, false)) | color(ACCENT) | bold,
                             text("  " + display_text(match.description, false)) | color(MUTED) | flex}));
    }
    layout.push_back(hbox({text("› ") | color(ACCENT) | bold, input_->Render() | flex}) |
                     size(HEIGHT, EQUAL, input_height));
  }

  const std::string padding(margin, ' ');
  const bool attention = permission || url || editor || auth_review_ || client_.state() == State::Failed;
  auto status = render_status_line(width, margin, attention);
  if (layout.empty()) return status;
  return vbox({hbox({text(padding), vbox(std::move(layout)) | flex, text(padding)}), std::move(status)});
}

std::string Tui::view_hint(bool palette) {
  if (!pending_key_.empty()) return pending_key_ + " …";
  if (!binding_notice_.empty()) return display_text(binding_notice_, false);
  const auto* permission = client_.permission();
  const auto* url = client_.url_elicitation();
  const auto* editor = active_form_editor();
  if (permission) {
    return "↑/↓ select · Enter confirm · PgUp/PgDn scroll · C-g cancel";
  }
  const auto escape = keybindings_.contains("C-g") ? "Esc / C-g" : "Esc";
  if (url) {
    return url_review_.reviewed ? "o open in browser · d decline · Esc cancel · PgUp/PgDn scroll"
                                : "PgDn review URL · d decline · Esc cancel";
  }
  if (editor) {
    switch (editor->mode) {
      case FormEditor::Mode::Review:
        return form_editor_ ? "↑/↓ select · Enter edit or submit · Del clear · Esc cancel"
                            : "↑/↓ select · Enter edit or insert · Del clear · Esc cancel";
      case FormEditor::Mode::Text:
        return std::format("Enter keep value · {} back · C-c cancel", escape);
      case FormEditor::Mode::Choices:
        return "↑/↓ select · Space toggle multiple · Enter keep · Esc back";
    }
  }
  if (auth_review_) {
    return auth_review_->reviewed ? "y run sign-in · Esc cancel · PgUp/PgDn scroll"
                                  : "PgDn review sign-in · Esc cancel";
  }
  if (session_browser_) {
    const auto& browser = *session_browser_;
    if (browser.confirm_delete) return "y remove · n/Esc keep";
    if (browser.deleting) return "Removing session…";
    const bool can_delete = !browser.waiting && !browser.entries.empty() && client_.can_delete_sessions();
    return std::string("↑/↓ select · Enter open · Tab scope") + (browser.next_cursor ? " · n more" : "") +
           (can_delete ? " · d remove" : "") + " · Esc close";
  }
  if (config_browser_) return std::format("↑/↓ select · Enter confirm · {} back", escape);
  if (tool_browser_) {
    const auto& browser = *tool_browser_;
    const auto& target = browser.details ? browser.details : browser.selection;
    const bool stoppable = target && client_.can_cancel_activity(*target) &&
                           (!browser.background_only ||
                            (client_.background() && std::ranges::contains(*client_.background(), *target)));
    const auto keys = browser.details ? "PgUp/PgDn scroll" : "↑/↓ select · Enter inspect";
    return std::format("{} · {} {}{}", keys, escape, browser.details ? "back" : "close", stoppable ? " · x stop" : "");
  }
  if (link_browser_) return "↑/↓ select · Enter open in pager · Tab scope · Esc back";
  if (help_view_) {
    return std::format("{} close · Tab {} · ↑/↓ scroll", escape,
                       help_view_->agent_commands ? "local help" : "agent commands");
  }
  if (palette) return "↑/↓ select · Tab complete · Enter run · Esc close";
  if (welcome_ && !welcome_->sessions.empty() && client_.state() == State::Ready && draft_.empty() &&
      attachments_.empty()) {
    return "↑/↓ select session · Enter reopen · Esc back to prompt";
  }

  auto hint = plan_summary();
  const auto append = [&hint](std::string_view detail) {
    if (!hint.empty()) hint += " · ";
    hint += detail;
  };
  if (const auto pending = client_.pending_prompt_count(); pending > 0) {
    append(std::format("{} awaiting acceptance", pending));
  }
  if (const auto& work = client_.background(); work && !work->empty()) {
    append(std::format("{} background · M-x background", work->size()));
  }
  if (!attachments_.empty()) append(std::format("{} attached", attachments_.size()));
  if (!transcript_.following()) append("M-> follow new output");
  return hint;
}

}  // namespace mitten::tui
