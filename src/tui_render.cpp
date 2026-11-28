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

#include "file_uri.hpp"
#include "tui_app.hpp"

namespace mitten::tui {

using namespace ftxui;

std::string Tui::plan_summary() const {
  if (active_session().state() != State::Running && active_session().state() != State::Cancelling) {
    return {};
  }
  std::size_t total = 0;
  std::size_t done = 0;
  const acp_v1::PlanEntry* current = nullptr;
  bool has_markdown = false;
  for (const auto& plan : active_session().plans()) {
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
  const auto choice = std::ranges::find(option->choices, option->current, &acp_v1::ConfigChoice::value);
  if (choice != option->choices.end() && !choice->name.empty()) return display_text(choice->name, false);
  if (const auto* value = std::get_if<std::string>(&option->current)) return display_text(*value, false);
  return {};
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

}  // namespace

Element Tui::Spinner::render(std::string_view frame) const {
  auto marker = text(std::string(frame)) | style(role);
  if (selected) marker |= style(StyleRole::Selection);
  return marker;
}

Element Tui::render_spinner(Spinner spinner) {
  auto& target = spinners_.emplace_back(std::move(spinner));
  return target.render(drawn_spinner_) | reflect(target.box);
}

void Tui::draw_spinners() {
  if (!animate_spinner_) return;
  const auto frame = spinner_frame(settings_.spinner_type);
  if (frame == drawn_spinner_) return;
  const auto [columns, lines] = Terminal::Size();
  if (columns != screen_.dimx() || lines != screen_.dimy() || !screen_.GetSelection().empty()) return;

  // Batch the cell updates and leave the cursor at the input position.
  std::string output;
  for (const auto& spinner : spinners_) {
    if (spinner.box.IsEmpty() || !Box::Intersection(spinner.box, prefix_hint_box_).IsEmpty()) continue;
    Screen glyph(string_width(frame), 1);
    Render(glyph, spinner.render(frame));
    output += std::format("\033[{};{}H{}", spinner.box.y_min + 1, spinner.box.x_min + 1, glyph.ToString());
  }
  if (!output.empty()) std::cout << "\033[?2026h\0337" << output << "\0338\033[?2026l" << std::flush;
  drawn_spinner_ = frame;
}

Element Tui::render_status_line(int width, bool attention) {
  const bool waiting_for_user = active_session().permission() || active_session().url_elicitation() || active_session().form();
  const bool stopped = active_session().agent_stopped();
  const bool timed_out = active_session().cancel_timed_out();
  auto status = waiting_for_user && !stopped && !timed_out ? "Action required"
                                                           : display_text(active_session().status(), false);

  const auto context = context_label();
  const int context_width = string_width(context) + 2;
  const bool show_context = width >= context_width + std::min(8, string_width(status));
  const int available = width - (show_context ? context_width : 0);
  status = fit_head(std::move(status), std::min(28, available));

  Elements bar;
  if (const int details_space = available - string_width(status) - 2; details_space >= 4) {
    const auto& options = active_session().config_options();
    auto model = config_label(options, "model");
    const auto effort = config_label(options, "thought_level", "reasoning_effort");
    if (model.empty()) model = display_text(agent_name(), false);

    const auto* home = std::getenv("HOME");
    auto cwd = display_text(abbreviate_home(active_session().cwd(), home ? home : ""), false);
    const auto branch = display_text(git_branch_status_.branch(), false);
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
      bar.push_back(text(settings) | style(StyleRole::StatusSettings));
    }
    if (!directory.empty()) {
      if (separator_width > 0) bar.push_back(text(" · "));
      bar.push_back(text(directory) | style(StyleRole::StatusDirectory));
    }
  }

  bar.push_back(filler());
  bar.push_back(text(status) | style(attention ? StyleRole::StatusAttention : StyleRole::StatusLabel));
  if (show_context) bar.push_back(text("  " + context));

  return hbox(std::move(bar)) | xflex | style(StyleRole::StatusBar);
}

Element Tui::render_permission(const acp_v1::PermissionRequest& request, int width) {
  constexpr std::string_view heading = "Permission request";
  const bool v2 = active_session().protocol_version() == 2;
  if (v2 && (pane_height_ < 2 || width < string_width(heading))) {
    return text(fit_head("Permission request · enlarge terminal", width)) | style(StyleRole::Warning, true);
  }
  std::vector<Row> rows;
  wrap(rows, heading, width, StyleRole::Warning, {}, true);
  wrap(rows, request.title, width);
  if (request.description) wrap(rows, *request.description, width);
  if (const auto* tool = request.tool()) {
    const auto title = tool->title.value_or(tool->tool_call_id);
    if (title != request.title) wrap(rows, "Tool  " + title, width, StyleRole::Secondary);
    describe_tool(rows, *tool, width);
  } else if (const auto* command = std::get_if<acp_v1::PermissionCommand>(&request.subject)) {
    wrap(rows, "Command  " + command->command, width);
    wrap(rows, "Directory  " + command->cwd, width);
    if (command->tool_call_id) wrap(rows, "Tool call  " + *command->tool_call_id, width, StyleRole::Secondary);
    if (command->terminal_id) wrap(rows, "Terminal  " + *command->terminal_id, width, StyleRole::Secondary);
  }
  rows.push_back({});

  int start = -1;
  int end = -1;
  for (auto index = 0; index < static_cast<int>(request.options.size()); ++index) {
    const auto& option = request.options[index];
    const int first = static_cast<int>(rows.size());
    wrap(rows, "  " + option.name + " [" + option.kind + "]", width);
    if (active_view().permission_choice == index) {
      start = first;
      end = static_cast<int>(rows.size());
    }
  }

  active_view().permission_bottom = last_page(rows.size(), pane_height_);
  if (std::exchange(active_view().reveal_choice, false) && start >= 0) {
    if (start < active_view().permission_top || end - start > pane_height_) {
      active_view().permission_top = start;
    } else if (end > active_view().permission_top + pane_height_) {
      active_view().permission_top = end - pane_height_;
    }
  }
  auto& top = active_view().permission_top;
  top = std::clamp(top, 0, active_view().permission_bottom);
  if (const auto sequence = active_session().permission_sequence(); v2 && sequence) {
    const auto choice = start >= top && end <= top + pane_height_ ? active_view().permission_choice : std::nullopt;
    rendered_permission_ = RenderedPermission{
        .target = active_session().target(), .sequence = *sequence, .width = width, .choice = choice};
  }
  return render_rows(rows, top, pane_height_, start, end);
}

Element Tui::render_config() const {
  const auto& browser = *active_view().config_browser;
  std::vector<Row> rows;
  if (browser.choice) {
    const auto& option = browser.options[browser.selected];
    rows.push_back({display_text(option.name, false), StyleRole::Heading});
    for (const auto& choice : option.choices) {
      auto name = display_text(choice.name, false);
      if (choice.value == option.current) name += " (current)";
      if (choice.description) name += "  " + display_text(*choice.description, false);
      rows.push_back({std::move(name)});
    }
  } else {
    rows.push_back({"Session settings", StyleRole::Heading});
    if (browser.options.empty()) rows.push_back({"No session settings available", StyleRole::Secondary});
    for (const auto& option : browser.options) {
      auto line = display_text(option.name, false);
      const auto selected = std::ranges::find(option.choices, option.current, &acp_v1::ConfigChoice::value);
      if (selected != option.choices.end()) line += "  " + display_text(selected->name, false);
      rows.push_back({std::move(line)});
    }
  }
  return render_menu(rows, pane_height_, browser.options.empty() ? -1 : browser.choice.value_or(browser.selected) + 1);
}

std::vector<acp_v1::ActivityId> Tui::tool_choices() const {
  if (!active_view().tool_browser->background_only) return active_view().transcript.tools();
  return active_session().background().value_or(std::vector<acp_v1::ActivityId>{});
}

Element Tui::render_tools(int width) {
  auto& browser = *active_view().tool_browser;
  std::vector<Row> rows;
  const auto* tool = browser.details ? active_view().transcript.tool(*browser.details) : nullptr;
  if (!tool) {
    browser.details.reset();
    const auto tools = tool_choices();
    rows.push_back({browser.background_only ? "Background work" : "Tool calls", StyleRole::Heading});
    if (tools.empty()) {
      browser.selection.reset();
      const auto message = !browser.background_only ? "No tool calls in this conversation."
                           : active_session().background()  ? "No background work."
                                                    : "The agent has not reported background work.";
      rows.push_back({message, StyleRole::Secondary});
      return render_rows(rows, 0, pane_height_);
    }
    if (browser.selection) {
      const auto selected = std::ranges::find(tools, *browser.selection);
      if (selected != tools.end()) browser.selected = static_cast<int>(selected - tools.begin());
    }
    browser.selected = std::clamp(browser.selected, 0, static_cast<int>(tools.size()) - 1);
    browser.selection = tools[browser.selected];
    for (const auto& id : tools) {
      const auto* entry = active_view().transcript.tool(id);
      auto label = std::string(activity_label(id.kind));
      if (entry)
        label += " · " + activity_status(*entry) + " · " + entry->title.value_or(id.id);
      else
        label += " · " + id.id;
      rows.push_back({display_text(label, false)});
    }
    return render_menu(rows, pane_height_, browser.selected + 1);
  }
  wrap(rows, tool->title.value_or(tool->tool_call_id), width, StyleRole::Heading);
  wrap(rows, activity_status(*tool), width, StyleRole::Secondary);
  describe_tool(rows, *tool, width);
  browser.bottom = last_page(rows.size(), pane_height_);
  browser.top = std::clamp(browser.top, 0, browser.bottom);
  return render_rows(rows, browser.top, pane_height_);
}

Element Tui::render_attachments(int width) const {
  auto heading = text(fit_head("Queued attachments", width)) | style(StyleRole::Heading);
  if (pane_height_ <= 1) return heading;
  std::vector<Row> rows;
  for (const auto& attachment : active_view().attachments) {
    const std::string_view uri = attachment.uri ? *attachment.uri : std::string_view{};
    constexpr std::string_view FILE_SCHEME = "file://";
    auto path = attachment.name.value_or(std::string(uri));
    if (uri.starts_with(FILE_SCHEME)) {
      if (const auto decoded = decode_uri_path(uri.substr(FILE_SCHEME.size()))) {
        const auto relative = std::filesystem::path(*decoded).lexically_relative(active_session().cwd());
        path = relative.empty() ? *decoded : relative.string();
      }
    }
    const auto kind = attachment.type == "image" ? "Image  " : "File  ";
    if (width <= string_width(kind) + 2) {
      rows.push_back({fit_tail(display_text(path, false), width)});
    } else {
      rows.push_back({kind + fit_tail(display_text(path, false), width - string_width(kind))});
    }
  }
  const int selected = rows.empty() ? -1 : *active_view().attachment_selection;
  if (rows.empty()) rows.push_back({fit_head("No queued attachments", width), StyleRole::Secondary});
  return vbox({std::move(heading), render_menu(rows, pane_height_ - 1, selected)});
}

Element Tui::render_prefix_hints(int width, int height, const KeybindingContext& context) const {
  if (height <= 0 || width < 5) return {};
  const auto prefix = pending_key_ + ' ';
  std::vector<std::pair<std::string_view, std::string_view>> hints;
  int widest = 0;
  for (auto binding = keybindings_.lower_bound(prefix);
       binding != keybindings_.end() && binding->first.starts_with(prefix); ++binding) {
    if (!keybinding_available(*binding, context)) continue;
    const auto key = std::string_view(binding->first).substr(prefix.size());
    hints.emplace_back(key, binding->second);
    widest = std::max(widest, static_cast<int>(key.size() + 2 + binding->second.size()));
  }
  if (hints.empty()) return {};

  const int cell_width = std::min(widest + 2, width);
  const int columns = width / cell_width;
  const bool show_title = height > 1;
  const int count = std::min(static_cast<int>(hints.size()), (height - show_title) * columns);
  Elements rows;
  if (show_title) {
    auto title = pending_key_ + " bindings";
    if (count < static_cast<int>(hints.size())) title += std::format(" · {} more", hints.size() - count);
    rows.push_back(text(fit_head(std::move(title), width)) | style(StyleRole::HintLabel));
  }
  for (int index = 0; index < count;) {
    Elements row;
    for (int column = 0; column < columns && index < count; ++column, ++index) {
      const auto& [key, action] = hints[index];
      auto label = fit_head(std::string(key), cell_width);
      const auto remaining = cell_width - string_width(label);
      auto name = remaining > 2 ? "  " + fit_head(std::string(action), remaining - 2) : std::string{};
      row.push_back(hbox({text(std::move(label)) | style(StyleRole::HintLabel), text(std::move(name))}) |
                    size(WIDTH, EQUAL, cell_width));
    }
    rows.push_back(hbox(std::move(row)));
  }
  return clear_under(vbox(std::move(rows)) | style(StyleRole::PrefixHints));
}

Element Tui::render() {
  update();
  rendered_permission_.reset();
  const auto [columns, lines] = Terminal::Size();
  const int width = std::max(1, columns);
  const auto* interaction = interaction_view();
  const auto* permission = session_browser_ ? nullptr : active_session().permission();
  const auto* url = interaction ? interaction->url() : nullptr;
  auto* editor = active_form_editor();
  const bool auth_review = interaction && interaction->auth_review;
  const bool choosing_buffer = restart_confirmation_ || close_confirmation_ || showing_buffer_picker();
  const bool closing = active_session().state() == State::ClosingSession;
  const bool modal = closing || choosing_buffer || permission || url || editor || auth_review || session_browser_ ||
                     active_view().config_browser || active_view().tool_browser || active_view().link_browser ||
                     active_view().attachment_selection || help_view_;
  const bool stopped = active_session().agent_stopped() && !session_browser_ && !choosing_buffer;
  if (!modal && !stopped) replay_mention_keys();
  const bool recovery = palette_mode_ == PaletteMode::Recovery && !session_browser_ && !choosing_buffer;
  const bool palette = palette_open_ && (!modal || stopped || recovery);
  const bool mention = palette && palette_mode_ == PaletteMode::FileMention;
  const bool suggest_prompt_commands = !palette && !modal && !active_view().prompt_history.searching() &&
                                       !active_view().transcript.searching();
  const auto matches = palette && !mention    ? local_suggestions()
                       : suggest_prompt_commands ? agent_suggestions()
                                                 : std::vector<CommandSuggestion>{};
  const int draft_height =
      std::clamp(static_cast<int>(std::ranges::count(draft_, '\n')) + 1, 1, std::clamp(lines / 4, 1, 5));
  const auto hint = view_hint(palette);
  const int input_height = lines < 3 ? 0 : palette ? 1 : modal ? 0 : draft_height;
  const int hint_height = !hint.empty() && lines > input_height + 2 ? 1 : 0;
  const int divider_height = input_height > 0 && lines > input_height + hint_height + 2 ? 1 : 0;
  const int match_count = mention                      ? static_cast<int>(mention_matches_.size())
                          : palette && matches.empty() ? 1
                                                       : static_cast<int>(matches.size());
  const int matches_height = std::min(
      match_count, std::clamp(lines - input_height - hint_height - divider_height - 2, 0, std::min(lines / 6, 5)));
  pane_height_ = std::max(1, lines - 1 - input_height - matches_height - hint_height - divider_height);
  const bool working = !active_session().agent_stopped() &&
                       (active_session().state() == State::Running || active_session().state() == State::Cancelling);
  const bool animate_prompt = input_height > 0 && !palette && working && !active_session().cancel_timed_out();
  spinners_.clear();
  prefix_hint_box_ = {.x_max = -1};
  drawn_spinner_ = spinner_frame(settings_.spinner_type);

  Elements layout;
  if (lines > 1) {
    layout.push_back(help_view_ && help_view_->debug ? render_help(width)
                     : choosing_buffer       ? render_buffers(width)
                     : permission            ? render_permission(*permission, width)
                     : url                   ? render_url(width, *url)
                     : editor                ? render_form(width, *editor)
                     : auth_review           ? render_auth_review(width)
                     : session_browser_      ? render_sessions(width)
                     : closing               ? active_view().transcript.render(width, pane_height_, false)
                     : active_view().config_browser ? render_config()
                     : active_view().tool_browser   ? render_tools(width)
                     : active_view().link_browser   ? render_links(width)
                     : active_view().attachment_selection ? render_attachments(width)
                     : help_view_            ? render_help(width)
                     : showing_session_intro()     ? render_session_intro(width)
                                             : active_view().transcript.render(width, pane_height_, working));
  }
  if (divider_height) layout.push_back(separator());
  if (hint_height) {
    layout.push_back(text(fit_head(active_view().transcript.searching() && !modal ? view_hint(palette) : hint, width)) |
                     style(StyleRole::Secondary));
  }
  if (mention && input_height) {
    if (matches_height > 0) {
      std::vector<Row> rows;
      for (const auto& match : mention_matches_) {
        rows.push_back({fit_tail(display_text(match, false), width), StyleRole::Secondary});
      }
      layout.push_back(render_menu(rows, matches_height, palette_selected_));
    }
    layout.push_back(hbox({text("@ File path ") | style(StyleRole::Heading), palette_input_->Render() | flex}));
  } else if (palette && input_height) {
    std::vector<Row> rows;
    for (const auto& match : matches) {
      auto label = std::string(match.name);
      if (!match.description.empty()) label += "  " + std::string(match.description);
      rows.push_back({display_text(label, false), StyleRole::Secondary});
    }
    if (rows.empty()) {
      if (snippet_prefix()) {
        const auto message = *snippet_files_ ? "No matching prompt snippets" : snippet_files_->error();
        rows.push_back({display_text(message, false), StyleRole::Secondary});
      } else {
        rows.push_back({"No matching local commands", StyleRole::Secondary});
      }
    }
    if (matches_height > 0) {
      layout.push_back(render_menu(rows, matches_height, matches.empty() ? -1 : palette_selected_));
    }
    layout.push_back(hbox({text("M-x ") | style(StyleRole::Heading), palette_input_->Render() | flex}));
  } else if (input_height) {
    for (int index = 0; index < matches_height; ++index) {
      const auto& match = matches[index];
      const std::string name = "/" + std::string(match.name);
      layout.push_back(
          hbox({text(display_text(name, false)) | style(StyleRole::Heading),
                text("  " + display_text(match.description, false)) | style(StyleRole::Secondary) | flex}));
    }
    auto marker =
        animate_prompt ? render_spinner({.role = StyleRole::PromptMarker}) : text("›") | style(StyleRole::PromptMarker);
    layout.push_back(hbox({std::move(marker), text(" "), input_->Render() | flex}) | size(HEIGHT, EQUAL, input_height));
  }

  const bool attention = permission || url || editor || auth_review || active_session().state() == State::Failed;
  auto status = help_view_ && help_view_->debug ? text("") : render_status_line(width, attention);
  if (layout.empty()) return status;
  auto frame = vbox({vbox(std::move(layout)), std::move(status)});
  const auto hint_at = prefix_hint_at_.load();
  if (hint_at != std::chrono::steady_clock::time_point{} && std::chrono::steady_clock::now() >= hint_at) {
    const int bottom = input_height + 1;
    const int height = std::min(lines - bottom, std::max(2, lines / 2));
    const auto context = keybinding_context(modal || buffer_picker_, editor, permission || url);
    if (auto hints = render_prefix_hints(width, height, context)) {
      rendered_permission_.reset();
      // Keep the transcript and input in the original layout under the overlay.
      auto overlay = vbox({filler(), std::move(hints) | reflect(prefix_hint_box_),
                           filler() | size(HEIGHT, EQUAL, bottom)});
      frame = dbox({std::move(frame), std::move(overlay)});
    }
  }
  if (rendered_permission_) rendered_permission_->height = lines;
  return frame;
}

std::string Tui::view_hint(bool palette) {
  const auto stop = keybindings_.find(TURN_CANCEL_SEQUENCE);
  const bool default_turn_cancel = stop != keybindings_.end() && stop->second == "cancel";
  if (!pending_key_.empty() && prefix_hint_at_.load() == std::chrono::steady_clock::time_point{}) {
    return pending_key_ + " …";
  }
  if (!binding_notice_.empty()) return display_text(binding_notice_, false);
  if (restart_confirmation_) return "y restart · n/Esc keep running · PgUp/PgDn scroll";
  if (palette && palette_mode_ == PaletteMode::Recovery) return "restart-agent force · debug-info · Esc close";
  if (help_view_ && help_view_->debug) return "Esc close · ↑/↓ scroll";
  if (!palette && active_session().cancel_timed_out() && !session_browser_ && !buffer_picker_ && !close_confirmation_)
    return "M-x restart-agent force to recover";
  if (active_session().agent_stopped() && !session_browser_ && !buffer_picker_ && !close_confirmation_) {
    if (!palette) return "M-x restart-agent to recover";
    if (palette_mode_ == PaletteMode::Commands) return "Enter run · Esc close";
  }
  if (close_confirmation_) return "y discard and close · n/Esc keep";
  const bool picker = showing_buffer_picker();
  const auto* interaction = interaction_view();
  const auto* permission = session_browser_ ? nullptr : active_session().permission();
  const auto* url = interaction ? interaction->url() : nullptr;
  const auto* editor = active_form_editor();
  const bool auth_review = interaction && interaction->auth_review;
  if (picker || (session_browser_ && !url && !editor && !auth_review)) {
    const auto* browser = session_browser_ ? &*session_browser_ : nullptr;
    if (!picker) {
      if (browser->confirm_delete) return "y remove · n/Esc keep";
      if (browser->deleting) return "Removing session…";
      if (browser->snapshot() && browser->snapshot()->catalog_only()) {
        const auto state = browser->snapshot()->state();
        if (state == State::Authenticating) return "Esc close";
        if (state == State::AuthenticationRequired) {
          return catalog_auth_methods().empty() ? "Esc close" : "↑/↓ select · Enter sign in · Esc close";
        }
      }
    }
    const auto shortcut = [&](std::string_view action) -> std::string {
      const auto binding = std::ranges::find_if(keybindings_, [action](const auto& binding) {
        return binding.second == action;
      });
      return binding == keybindings_.end() ? "" : binding->first;
    };
    const auto search_key = shortcut(CATALOG_SEARCH_BINDING);
    const auto delete_key = shortcut(CATALOG_DELETE_BINDING);
    const bool more = browser && browser->next_cursor;
    const bool can_delete = !picker && !browser->entries.empty() && browser->can_delete();
    if (catalog_filter_->search) {
      auto hint = std::string("Tab scope");
      if (more && !search_key.empty()) hint += " · " + search_key + " more";
      hint += keybindings_.contains("C-g") ? " · Esc/C-g clear" : " · Esc clear";
      hint += " · ↑/↓ select · Enter open · e edit roots";
      if (can_delete && !delete_key.empty()) hint += " · " + delete_key + " remove";
      return hint;
    }
    auto hint = std::string("Tab scope · e edit roots");
    if (!search_key.empty()) hint += " · " + search_key + " search";
    if (more) hint += " · n more";
    hint += " · ↑/↓ select · Enter open";
    if (can_delete) hint += " · d remove";
    return hint + " · Esc close";
  }
  if (permission) {
    if (active_session().protocol_version() == 2) {
      return default_turn_cancel && active_session().can_cancel()
                 ? "↑/↓ select · Enter confirm · Esc dismiss · C-c C-c stop turn"
                 : "↑/↓ select · Enter confirm · Esc dismiss · PgUp/PgDn scroll";
    }
    return default_turn_cancel ? "↑/↓ select · Enter confirm · C-c C-c stop turn"
                               : "↑/↓ select · Enter confirm · PgUp/PgDn scroll";
  }
  const auto escape = keybindings_.contains("C-g") ? "Esc / C-g" : "Esc";
  if (url) {
    return interaction->url_review.reviewed ? "o open in browser · d decline · Esc cancel · PgUp/PgDn scroll"
                                             : "PgDn review URL · d decline · Esc cancel";
  }
  if (editor) {
    switch (editor->mode) {
      case FormEditor::Mode::Review:
        return ((interaction && interaction->form_editor) || active_view().directory_editor ||
                active_view().workspace_editor)
                   ? "↑/↓ select · Enter edit or submit · Del clear · Esc cancel"
                   : "↑/↓ select · Enter edit or insert · Del clear · Esc cancel";
      case FormEditor::Mode::Text:
        return std::format("Enter keep value · {} back · C-c cancel", escape);
      case FormEditor::Mode::Choices:
        return "↑/↓ select · Space toggle multiple · Enter keep · Esc back";
    }
  }
  if (auth_review) {
    return interaction->auth_review->reviewed ? "y run sign-in · Esc cancel · PgUp/PgDn scroll"
                                               : "PgDn review sign-in · Esc cancel";
  }
  if (active_session().state() == State::ClosingSession) return {};
  if (active_view().config_browser) {
    if (active_view().config_browser->choice) {
      return std::format("↑/↓ select · Enter apply · {} {}", escape, active_view().config_browser->direct ? "close" : "back");
    }
    if (active_session().state() == State::SettingConfig || active_view().config_browser->options.empty()) {
      return std::format("{} close", escape);
    }
    return std::format("↑/↓ select · Enter open · {} close", escape);
  }
  if (active_view().tool_browser) {
    const auto& browser = *active_view().tool_browser;
    const auto& target = browser.details ? browser.details : browser.selection;
    const bool stoppable =
        target && active_session().can_cancel_activity(*target) &&
        (!browser.background_only || (active_session().background() && std::ranges::contains(*active_session().background(), *target)));
    const auto keys = browser.details ? "PgUp/PgDn scroll" : "↑/↓ select · Enter inspect";
    return std::format("{} · {} {}{}", keys, escape, browser.details ? "back" : "close", stoppable ? " · x stop" : "");
  }
  if (active_view().link_browser) return "↑/↓ select · Enter open · Tab scope · Esc back";
  if (active_view().attachment_selection) {
    return active_view().attachments.empty() ? std::format("{} close", escape)
                                             : std::format("↑/↓ select · Del/d remove · {} close", escape);
  }
  if (help_view_) {
    return std::format("{} close · Tab {} · ↑/↓ scroll", escape,
                       help_view_->agent_commands ? "local help" : "agent commands");
  }
  if (palette && palette_mode_ == PaletteMode::FileMention) {
    if (mention_search_pending_) return "Searching files… · Esc cancel";
    if (mention_index_limited_) return "File index limit reached · type an explicit path for more · Esc cancel";
    return "↑/↓ select · Tab complete · Enter open or insert · Esc cancel · @@ insert @";
  }
  if (palette) return "↑/↓ select · Tab complete · Enter run · Esc close";
  if (active_view().transcript.searching()) return active_view().transcript.search_hint();
  if (active_view().transcript.selecting_details())
    return std::format("↑/↓ select · Enter/Space toggle · {} back to prompt", escape);
  if (active_view().prompt_history.searching()) {
    if (active_view().prompt_archive_load) {
      return std::format("Loading prompt history · {} · {} cancel",
                         display_text(active_view().prompt_history.search_query(), false), escape);
    }
    return std::format("{} history search · {} · Enter keep · {} cancel",
                       active_view().prompt_history.search_matched() ? "Reverse" : "No match in",
                       display_text(active_view().prompt_history.search_query(), false), escape);
  }
  if (navigation_ && navigation_->sequence == navigation_sequence_) {
    if (const auto opening = views_.find(navigation_->target); opening != views_.end()) {
      const auto& snapshot = *opening->second.snapshot;
      const auto state = snapshot.state();
      if (state == State::Starting || state == State::CreatingSession || state == State::LoadingSession) {
        return display_text(snapshot.status(), false);
      }
    }
  }
  if (active_view().welcome && !active_view().welcome->sessions.empty() && active_session().awaiting_first_prompt() &&
      active_session().state() == State::Ready && draft_.empty() && active_view().attachments.empty()) {
    return "↑/↓ select session · Enter reopen · Esc back to prompt";
  }

  auto hint = plan_summary();
  const auto append = [&hint](std::string_view detail) {
    if (!hint.empty()) hint += " · ";
    hint += detail;
  };
  if (const auto pending = active_session().pending_prompt_count(); pending > 0) {
    append(std::format("{} awaiting acceptance", pending));
  }
  if (const auto& work = active_session().background(); work && !work->empty()) {
    append(std::format("{} background · M-x background", work->size()));
  }
  const auto& files = active_view().attachments;
  const auto links = std::ranges::count(files, "resource_link", &acp_v1::Content::type);
  if (links > 0) append(std::format("{} linked", links));
  if (const auto images = std::ssize(files) - links; images > 0) append(std::format("{} attached", images));
  if (!files.empty()) append("M-x attachments");
  if (const auto mode = config_label(active_session().config_options(), "mode"); !mode.empty()) append("Mode " + mode);
  if (!active_view().transcript.following()) append("M-> follow new output");
  return hint;
}

}  // namespace mitten::tui
