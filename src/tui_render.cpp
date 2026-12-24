#include <algorithm>
#include <array>
#include <chrono>
#include <format>
#include <ftxui/dom/node_decorator.hpp>
#include <ftxui/screen/string.hpp>
#include <ftxui/screen/terminal.hpp>
#include <initializer_list>
#include <memory>
#include <ranges>
#include <utility>

#include "file_uri.hpp"
#include "tui_app.hpp"
#include "tui_glyphs.hpp"
#include "tui_tool_details.hpp"

namespace mitten::tui {

using namespace ftxui;

namespace {

void append_echo_hint(std::string& hint, std::string_view detail) {
  if (detail.empty()) return;
  if (!hint.empty()) hint.append(" ").append(glyph::ECHO_SEPARATOR).append(" ");
  hint += detail;
}

std::string key_hints(std::initializer_list<std::string_view> details) {
  std::string hint;
  for (auto detail : details) append_echo_hint(hint, detail);
  return hint;
}

class UnfocusedElement : public NodeDecorator {
 public:
  using NodeDecorator::NodeDecorator;

  void ComputeRequirement() override {
    NodeDecorator::ComputeRequirement();
    requirement_.focused = {};
  }
};

}  // namespace

std::string Tui::plan_summary() const {
  if (active_session().state() != State::Running && active_session().state() != State::Cancelling) {
    return {};
  }
  std::size_t total = 0;
  std::size_t done = 0;
  const acp::PlanEntry* current = nullptr;
  bool has_markdown = false;
  for (const auto& plan : active_session().plans()) {
    if (const auto* entries = std::get_if<std::vector<acp::PlanEntry>>(&plan.content)) {
      total += entries->size();
      done += std::ranges::count(*entries, "completed", &acp::PlanEntry::status);
      if (const auto first = std::ranges::find(*entries, "in_progress", &acp::PlanEntry::status);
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

Tui::InteractionHeading Tui::interaction_heading(ViewSurface surface) {
  if (surface == ViewSurface::Permission) return {"Permission request", StyleRole::Permission};
  const auto agent = agent_name(*interaction_view()->snapshot);
  if (surface == ViewSurface::Form) return {"Question from " + agent, StyleRole::Elicitation};
  return {"Browser request from " + agent, StyleRole::Heading};
}

Element Tui::render_permission(const acp::PermissionRequest& request, int width, int& height, bool framed) {
  constexpr std::string_view heading = "Permission request";
  if (height < 2 || width < string_width(heading)) {
    height = 1;
    return text(fit_head("Permission request · enlarge terminal", width)) | style(StyleRole::Permission);
  }
  auto& view = active_view();
  std::vector<Row> rows;
  if (!framed) wrap(rows, heading, width, StyleRole::Permission);
  describe_permission(rows, request, width, view.permission_details);
  const int subject_end = static_cast<int>(rows.size());
  rows.push_back({});

  int start = -1;
  int end = -1;
  for (auto index = 0; index < static_cast<int>(request.options.size()); ++index) {
    const auto& option = request.options[index];
    const int first = static_cast<int>(rows.size());
    wrap(rows, "  " + permission_label(option.name) + " [" + permission_label(option.kind) + "]", width);
    if (view.permission_choice == index) {
      start = first;
      end = static_cast<int>(rows.size());
    }
  }

  height = std::min(height, static_cast<int>(rows.size()));
  view.permission_bottom = last_page(rows.size(), height);
  const bool reveal = std::exchange(view.reveal_choice, false);
  auto& top = view.permission_top;
  if (reveal && start >= 0) {
    if (start < top || end - start > height)
      top = start;
    else if (end > top + height)
      top = end - height;
  }
  top = std::clamp(top, 0, view.permission_bottom);
  if (const auto sequence = active_session().permission_sequence()) {
    // Input guards compare this with the terminal size, while `width` here excludes the interaction frame.
    rendered_permission_ = RenderedPermission{
        .target = active_session().target(),
        .sequence = *sequence,
        .width = terminal_size_().dimx,
        .pane_height = height,
        .top = top,
        .choice = view.permission_choice,
        .choice_start = start,
        .choice_end = end,
        .subject_end = subject_end,
        .raw_details = view.permission_details,
    };
  }
  return render_rows(rows, top, height, start, end);
}

void Tui::review_permission_frame(std::optional<RenderedPermission>& previous, int height) {
  if (!rendered_permission_) return;
  auto& frame = *rendered_permission_;
  frame.height = height;
  const bool same_layout = previous && previous->target == frame.target && previous->sequence == frame.sequence &&
                           previous->width == frame.width && previous->height == frame.height &&
                           previous->pane_height == frame.pane_height && previous->subject_end == frame.subject_end &&
                           previous->raw_details == frame.raw_details;
  if (same_layout) frame.reviewed_subject = previous->reviewed_subject;
  if (frame.top <= frame.reviewed_subject) {
    frame.reviewed_subject =
        std::max(frame.reviewed_subject, std::min(frame.subject_end, frame.top + frame.pane_height));
  }
  if (!frame.choice) return;

  const int rows = frame.choice_end - frame.choice_start;
  const int first = std::max(frame.top, frame.choice_start);
  const int end = std::min(frame.top + frame.pane_height, frame.choice_end);
  if (rows <= frame.pane_height) {
    frame.confirmable = first == frame.choice_start && end == frame.choice_end;
  } else {
    if (same_layout && previous->choice == frame.choice && previous->choice_start == frame.choice_start &&
        previous->choice_end == frame.choice_end) {
      frame.reviewed_rows = std::move(previous->reviewed_rows);
    } else {
      frame.reviewed_rows.resize(rows);
    }
    if (first < end) {
      auto visible = frame.reviewed_rows.begin() + (first - frame.choice_start);
      std::fill_n(visible, end - first, true);
      frame.confirmable = std::ranges::all_of(frame.reviewed_rows, std::identity{});
    }
  }
  const auto& option = active_session().permission()->options[*frame.choice];
  const bool denial = option.kind == "reject_once" || option.kind == "reject_always";
  frame.confirmable = frame.confirmable && (denial || frame.reviewed_subject == frame.subject_end);
}

bool Tui::showing_session_intro() const {
  if (!active_handle_ || !active_view().transcript.empty() || active_session().agent_stopped()) return false;
  const auto state = active_session().state();
  return state == State::Starting || state == State::CreatingSession || state == State::LoadingSession ||
         state == State::LoadingOptions;
}

Element Tui::render_session_intro(int width) const {
  return render_rows({{fit_head(display_text(active_session().status(), false), width), StyleRole::Secondary}}, 0,
                     pane_height_);
}

Element Tui::render_config(int width) const {
  const auto& browser = *active_view().config_browser;
  std::vector<Row> rows{{"Session settings", StyleRole::Heading}};
  std::vector<RowSuffix> suffixes;
  rows.push_back({});
  int bottom = 0;
  if (browser.choice) {
    const auto& option = browser.options[browser.selected];
    wrap(rows, option.name, width, StyleRole::Heading, "  ");
    rows.push_back({});
    const std::string indent(FORM_BODY_INDENT + string_width(glyph::RADIO_SELECTED) + 1, ' ');
    for (int index = 0; index < std::ssize(option.choices); ++index) {
      const auto& choice = option.choices[index];
      const bool focused = index == *browser.choice;
      const auto mark = choice.value == option.current ? glyph::RADIO_SELECTED : glyph::RADIO_UNSELECTED;
      if (focused) bottom = static_cast<int>(rows.size());
      append_form_control(rows, suffixes, width, display_text(choice.name, false), focused, StyleRole::Plain, mark);
      if (focused && choice.description && !choice.description->empty()) {
        rows.push_back({indent + fit_head(display_text(*choice.description, false), width - string_width(indent)),
                        StyleRole::Secondary});
        if (pane_height_ > 1) ++bottom;
      }
    }
  } else {
    const auto count = static_cast<int>(browser.options.size());
    for (int index = 0; index < count; ++index) {
      const auto& option = browser.options[index];
      const bool focused = index == browser.selected;
      if (focused) bottom = static_cast<int>(rows.size()) + 1;
      const auto selected = std::ranges::find(option.choices, option.current, &acp::ConfigChoice::value);
      append_form_field(rows, suffixes, width, display_text(option.name, false),
                        selected == option.choices.end() ? std::nullopt : std::optional{selected->name}, focused);
    }
    if (count) rows.push_back({});
    const bool focused = browser.selected == count;
    if (focused) bottom = static_cast<int>(rows.size());
    append_form_control(rows, suffixes, width, "[ Done ]", focused, StyleRole::Action);
  }
  return render_rows(rows, std::max(0, bottom + 1 - pane_height_), pane_height_, -1, -1, std::nullopt, suffixes);
}

std::vector<acp::ActivityId> Tui::tool_choices() const {
  if (!active_view().tool_browser->background_only) return active_view().transcript.tools();
  return active_session().background().value_or(std::vector<acp::ActivityId>{});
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
      if (entry) label += std::format(" {} {}", glyph::DETAIL_SEPARATOR, activity_status(*entry));
      label += std::format(" {} {}", glyph::DETAIL_SEPARATOR, entry ? entry->title.value_or(id.id) : id.id);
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

Element Tui::render_prefix_hints(int width, int height, const ViewContext& context) const {
  if (height < 3 || width < 7) return {};
  const int inner_width = width - 2;
  const auto prefix = pending_key_ + ' ';
  std::vector<std::pair<std::string_view, std::string_view>> hints;
  int widest = 0;
  for (auto binding = keybindings_.lower_bound(prefix);
       binding != keybindings_.end() && binding->first.starts_with(prefix); ++binding) {
    if (!keybinding_available(*binding, context)) continue;
    const auto key = std::string_view(binding->first).substr(prefix.size());
    hints.emplace_back(key, binding->second);
    widest = std::max(widest, string_width(key) + 2 + string_width(binding->second));
  }
  if (hints.empty()) return {};

  const int cell_width = std::min(widest + 2, inner_width);
  const int columns = inner_width / cell_width;
  const int count = std::min(static_cast<int>(hints.size()), (height - 2) * columns);
  auto title = pending_key_ + " bindings";
  if (count < static_cast<int>(hints.size()))
    title += std::format(" {} {} more", glyph::DETAIL_SEPARATOR, hints.size() - count);
  Elements rows;
  for (int index = 0; index < count;) {
    Elements row;
    for (int column = 0; column < columns && index < count; ++column, ++index) {
      const auto& [key, action] = hints[index];
      auto label = fit_head(std::string(key), cell_width);
      const auto remaining = cell_width - string_width(label);
      auto name = remaining > 2 ? "  " + fit_head(display_text(action, false), remaining - 2) : std::string{};
      row.push_back(
          hbox({text(std::move(label)) | bold, text(std::move(name)) | style(StyleRole::HintDescription)}) |
          size(WIDTH, EQUAL, cell_width));
    }
    rows.push_back(hbox(std::move(row)));
  }
  return clear_under(window(text(fit_head(" " + title + " ", inner_width)) | bold, vbox(std::move(rows))));
}

Element Tui::render_pane(int width, int terminal_height, bool working, const ViewContext& context) {
  using enum ViewSurface;
  switch (context.layers.pane()) {
    case BufferControls:
      return render_buffers(width, terminal_height);
    case Url: {
      const int allocated = pane_height_;
      return render_url(width, *context.url, pane_height_, false) | size(HEIGHT, EQUAL, allocated);
    }
    case Form: {
      if (!context.editor->inline_fields()) return render_form(width, *context.editor);
      const int allocated = pane_height_;
      return render_inline_form(width, *context.editor, pane_height_, false) | size(HEIGHT, EQUAL, allocated);
    }
    case AuthReview:
      return render_auth_review(width);
    case Sessions:
      return render_sessions(width, terminal_height);
    case Closing:
      return active_view().transcript.render(width, pane_height_, false);
    case Config:
      return render_config(width);
    case Tools:
      return render_tools(width);
    case Links:
      return render_links(width);
    case Attachments:
      return render_attachments(width);
    case SessionIntro:
      return render_session_intro(width);
    case Transcript:
      return active_view().transcript.render(width, pane_height_, working);
    default:
      std::unreachable();
  }
}

std::vector<Row> Tui::directory_choice_rows(int width, int height, int selected_index) const {
  std::vector<Row> rows;
  const int count = directory_choice_count();
  if (count == 0) {
    rows.push_back({directory_choices_ ? "No matching directories" : "Finding directories…", StyleRole::Secondary});
  }
  const int marker_width = string_width(glyph::FOCUS_MARKER);
  const int prefix_width = marker_width + 1;
  const int column = (width - prefix_width) / 3;
  const int top = std::max(0, selected_index - height + 1);
  for (int index = top; index < std::min(count, top + height); ++index) {
    const auto match = directory_choice(index);
    const bool selected = index == selected_index;
    Row row{.text = selected ? std::string(glyph::FOCUS_MARKER) : std::string(marker_width, ' ')};
    row.text += ' ';
    if (selected) row.spans.push_back({0, glyph::FOCUS_MARKER.size(), StyleRole::Selection});

    int path_width = width - prefix_width;
    if (!match.description.empty()) {
      constexpr std::string_view LABEL = "worktree ";
      const auto description = fit_tail(display_text(match.description, false), column - string_width(LABEL));
      row.text += LABEL;
      row.spans.push_back({row.text.size(), description.size(), match.description_role});
      row.text += description;
      row.text.append(std::max(1, column + 1 - string_width(LABEL) - string_width(description)), ' ');
      path_width -= column + 1;
    }
    const auto path = fit_tail(display_text(match.name, false), path_width);
    row.spans.push_back({row.text.size(), path.size(), StyleRole::WorkingDirectory});
    row.text += path;
    rows.push_back(std::move(row));
  }
  return rows;
}

Element Tui::render() {
  update();
  auto previous_permission = std::exchange(rendered_permission_, std::nullopt);
  rendered_question_.reset();
  const auto [columns, lines] = terminal_size_();
  const int width = std::max(1, columns);
  const auto before_replay = view_context();
  const bool replayed =
      !before_replay.layers.pane_modal() && !before_replay.layers.stopped_display() && replay_mention_keys();
  const auto context = replayed ? view_context() : before_replay;
  const auto& layers = context.layers;
  const auto& session = *context.session;
  const bool modal = layers.pane_modal();
  const auto pane = layers.pane();
  const bool interaction = layers.below_transcript(pane);
  const bool expanded = pane == ViewSurface::Permission && active_view().permission_details;
  const bool palette = layers.palette_visible();
  const bool mention = palette && layers.palette_mode == PaletteMode::FileMention;
  const bool suggest_prompt_commands =
      !interaction && !palette && !modal && !layers.history_searching && !layers.transcript_searching;
  if (palette && !mention) {
    sync_palette_candidates();
    if (directory_query_ && !directory_choices_) directory_choices_ = workspace_file_search_.take_matches();
    palette_selection_stale_ = false;
  }
  sync_directory_field(true);
  const bool directories = palette && directory_query_;
  const auto matches = palette && !mention && !directories ? local_suggestions()
                       : suggest_prompt_commands           ? agent_suggestions()
                                                           : std::vector<CommandSuggestion>{};
  const int draft_height =
      std::clamp(static_cast<int>(std::ranges::count(draft_, '\n')) + 1, 1, std::clamp(lines / 4, 1, 5));
  const int footer_height = lines >= 3 ? 2 : 1;
  const bool debug_view = pane == ViewSurface::Debug;
  const int header_height = !debug_view && lines >= (modal ? 8 : 4) ? 1 : 0;
  const int header_gap = header_height && lines >= (modal ? 9 : 6) ? 1 : 0;
  const int body_height = std::max(0, lines - footer_height - header_height - header_gap);
  const bool reserve_pane_row = body_height > 1 || (modal && !palette);
  const int input_limit = std::max(0, body_height - reserve_pane_row);
  const int input_height =
      lines < 3 || debug_view || (interaction && !palette) ? 0 : std::min(palette ? 1 : draft_height, input_limit);
  const int match_count = mention                      ? static_cast<int>(mention_matches_.size())
                          : directories                ? std::max(1, directory_choice_count())
                          : palette && matches.empty() ? 1
                                                       : static_cast<int>(matches.size());
  const int matches_height =
      std::min(match_count, std::clamp(body_height - input_height - 1, 0, std::min(lines / 6, 5)));
  const int pane_rows = body_height - input_height - matches_height;
  pane_height_ = std::max(1, pane_rows);
  interaction_box_ = {.x_max = -1};
  transcript_above_information_ = false;
  const bool working =
      !layers.agent_stopped && (session.state() == State::Running || session.state() == State::Cancelling);
  spinners_.clear();
  prefix_hint_box_ = {.x_max = -1};
  activity_box_ = {.x_max = -1};
  echo_box_ = {.x_max = -1};
  const auto now = std::chrono::steady_clock::now();

  Elements layout;
  Element interaction_body;
  int interaction_height = 0;
  if (interaction && pane_rows > 0) {
    interaction_height = expanded ? pane_rows : std::max(1, pane_rows - std::max(1, pane_rows / 3));
    // The frame marks the agent's pending request. Small terminals keep every row for its content instead.
    const bool framed = interaction_height >= 5 && width >= 16;
    const int frame_rows = framed ? 2 : 0;
    const int content_width = framed ? width - 4 : width;
    int content_height = interaction_height - frame_rows;
    if (pane == ViewSurface::Permission) {
      interaction_body = render_permission(*context.permission, content_width, content_height, framed);
    } else if (pane == ViewSurface::Form) {
      interaction_body = render_inline_form(content_width, *context.editor, content_height, framed);
    } else {
      interaction_body = render_url(content_width, *context.url, content_height, framed);
    }
    interaction_height = content_height + frame_rows;
    if (framed) {
      const auto heading = interaction_heading(pane);
      const auto name = display_text(heading.text, false);
      const std::array titles{
          std::format(" {} {} Waiting for your response ", name, glyph::DETAIL_SEPARATOR),
          std::format(" {} {} Waiting ", name, glyph::DETAIL_SEPARATOR),
      };
      const auto fitting = std::ranges::find_if(titles, [&](const auto& t) { return string_width(t) <= content_width; });
      const auto title = fitting != titles.end() ? *fitting : fit_head(" " + name + " ", content_width);
      interaction_body = window(text(title) | style(heading.role, true),
                                hbox({text(" "), std::move(interaction_body) | flex, text(" ")}));
    }
    pane_height_ = content_height;
    const int transcript_height = pane_rows - interaction_height;
    if (transcript_height > 0) {
      layout.push_back(active_view().transcript.render(width, transcript_height, false));
    }
  } else if (pane_rows > 0 && layers.information_window(pane)) {
    int window_height = pane_rows;
    auto window = render_information(pane, width, window_height);
    // Short information leaves the most recent transcript rows visible above the window.
    if (pane_rows > window_height) {
      transcript_above_information_ = pane == ViewSurface::Information;
      layout.push_back(active_view().transcript.render(width, pane_rows - window_height, false));
    }
    layout.push_back(std::move(window));
  } else if (pane_rows > 0) {
    layout.push_back(render_pane(width, lines, working, context));
  }
  if (layers.input_target() != ViewSurface::Permission) rendered_permission_.reset();
  if (matches_height > 0) {
    if (mention) {
      std::vector<Row> rows;
      for (const auto& match : mention_matches_) {
        rows.push_back({fit_tail(display_text(match, false), width), StyleRole::Secondary});
      }
      layout.push_back(render_menu(rows, matches_height, palette_selected_));
    } else if (directories) {
      layout.push_back(render_rows(directory_choice_rows(width, matches_height, palette_selected_), 0, matches_height));
    } else if (palette) {
      std::vector<Row> rows;
      for (const auto& match : matches) {
        const auto name = display_text(match.name, false);
        auto line = name;
        if (!match.description.empty()) line += "  " + display_text(match.description, false);
        Row row{.text = std::move(line), .role = match.description_role};
        if (!name.empty()) row.spans.push_back({0, name.size(), StyleRole::HelpCommand});
        rows.push_back(std::move(row));
      }
      if (rows.empty()) {
        if (const auto completion = name_completion(); completion == LocalCommandId::Launcher) {
          rows.push_back({settings_.launchers.empty() ? "No launchers configured" : "No matching launchers",
                          StyleRole::Secondary});
        } else if (completion == LocalCommandId::Snippet) {
          const auto message = *snippet_files_ ? "No matching prompt snippets" : snippet_files_->error();
          rows.push_back({display_text(message, false), StyleRole::Secondary});
        } else {
          rows.push_back({"No matching local commands", StyleRole::Secondary});
        }
      }
      layout.push_back(render_menu(rows, matches_height, matches.empty() ? -1 : palette_selected_));
    } else {
      for (int index = 0; index < matches_height; ++index) {
        const auto& match = matches[index];
        const std::string name = "/" + std::string(match.name);
        layout.push_back(
            hbox({text(display_text(name, false)) | style(StyleRole::Heading),
                  text("  " + display_text(match.description, false)) | style(StyleRole::Secondary) | flex}));
      }
    }
  }
  if (header_gap) layout.push_back(text(""));
  if (header_height) layout.push_back(render_prompt_header(width, now));
  if (interaction_body) layout.push_back(std::move(interaction_body) | reflect(interaction_box_));
  if (input_height) {
    if (palette) {
      layout.push_back(hbox({text(mention                 ? "@ File path "
                                  : palette_command_line_ ? ":"
                                                          : "M-x ") |
                                 style(StyleRole::Heading),
                             palette_input_->Render() | flex}));
    } else {
      auto draft = settings_.vi_mode ? render_vi_draft() : input_->Render();
      // Keep the draft scrolled to its caret while the pane owns terminal focus.
      if (modal) draft = std::make_shared<UnfocusedElement>(std::move(draft));
      layout.push_back(hbox({text(std::format("{} ", glyph::PROMPT_MARKER)) | style(StyleRole::PromptMarker),
                             std::move(draft) | flex}) |
                       size(HEIGHT, EQUAL, input_height));
    }
  }
  if (footer_height == 2) layout.push_back(render_settings_line(width));
  const auto hint_at = prefix_hint_at_.load();
  const int bottom = input_height + footer_height + header_height + header_gap;
  Element prefix_hints;
  if (hint_at != std::chrono::steady_clock::time_point{} && now >= hint_at) {
    const int height = std::min(lines - bottom, std::max(2, lines / 2));
    prefix_hints = render_prefix_hints(width, height, context);
    if (prefix_hints) {
      rendered_permission_.reset();
      if (session_browser_ && session_browser_->confirm_delete) {
        auto& coverage = session_browser_->confirm_delete->coverage;
        coverage.reviewed = false;
        coverage.reviewed_rows = 0;
      }
    }
  }
  if (!prefix_hints && pane_rows > 0 && pane == layers.input_target() &&
      (pane == ViewSurface::Url || (pane == ViewSurface::Form && context.editor->inline_fields()))) {
    if (const auto sequence = context.interaction->question_sequence()) {
      rendered_question_ = RenderedQuestion{context.interaction->snapshot->target(), *sequence, width, lines};
    }
  }
  review_permission_frame(previous_permission, lines);
  layout.push_back(render_echo(width, context, now));
  auto frame = vbox(std::move(layout));
  if (prefix_hints) {
    // Keep the transcript and input in the original layout under the overlay.
    auto overlay = vbox({filler(), std::move(prefix_hints) | reflect(prefix_hint_box_),
                         filler() | size(HEIGHT, EQUAL, bottom)});
    frame = dbox({std::move(frame), std::move(overlay)});
  }
  return frame;
}

std::string Tui::view_hint(const ViewContext& context) {
  echo_hint_keyed_ = false;
  using enum ViewSurface;
  const auto& layers = context.layers;
  const auto& session = *context.session;
  const auto pane = layers.pane();
  if (pane == QuitConfirmation) return "y quit · n/Esc back";
  const bool palette = layers.palette_visible();
  const auto stop = keybindings_.find(TURN_CANCEL_SEQUENCE);
  const bool default_turn_cancel =
      stop != keybindings_.end() && stop->second == local_command(LocalCommandId::Cancel).name;
  if (!pending_key_.empty() && prefix_hint_at_.load() == std::chrono::steady_clock::time_point{}) {
    return std::format("{} {}", pending_key_, glyph::PENDING_KEY);
  }
  if (!binding_notice_.empty()) return display_text(binding_notice_, false);
  if (layers.restart_confirmation) return "y restart · n/Esc keep running · PgUp/PgDn scroll";
  if (palette && directory_query_) {
    if (directory_choice_count() == 0)
      return "Enter use input · Esc close";
    return directory_choices_->limited ? "↑/↓ select · Tab fill · Enter use input · Type to narrow · Esc close"
                                       : "↑/↓ select · Tab fill · Enter use input · Esc close";
  }
  if (palette && layers.palette_mode == PaletteMode::Recovery) return "restart-agent force · debug-info · Esc close";
  if (pane == Debug) return "Esc close · ↑/↓ scroll · w copy";
  if (!palette && session.cancel_timed_out() && !layers.sessions && !layers.buffer_picker_open &&
      !layers.close_confirmation && !layers.title_editor) {
    return "M-x restart-agent force to recover";
  }
  if (layers.stopped_input()) {
    if (!palette) return "M-x restart-agent to recover";
    if (layers.palette_mode == PaletteMode::Commands) return "Enter run · Esc close";
  }
  if (layers.close_confirmation) return "y discard and close · n/Esc keep";
  if (layers.title_editor) {
    echo_hint_keyed_ = true;
    return key_hints({"Enter rename", keybindings_.contains("C-g") ? "Esc/C-g cancel" : "Esc cancel"});
  }
  const bool picker = layers.buffer_picker_visible;
  if (pane == BufferControls || pane == Sessions) {
    const auto* browser = session_browser_ ? &*session_browser_ : nullptr;
    if (browser) {
      if (!active_handle_ && picker) {
        if (!browser->snapshot()) return "Starting agent…";
        const auto state = browser->snapshot()->state();
        if (state == State::Starting) return "Initializing agent…";
        if (state == State::AuthenticationRequired || state == State::Authenticating || state == State::Failed)
          return display_text(browser->snapshot()->status(), false);
        if (browser->waiting) return "Loading sessions…";
      }
      if (browser->confirm_delete) {
        echo_hint_keyed_ = true;
        const auto& coverage = browser->confirm_delete->coverage;
        if (coverage.reviewed) return key_hints({"y remove", "n/Esc keep"});
        return key_hints({coverage.bottom > 0 ? "PgUp/PgDn review session" : "", "n/Esc keep"});
      }
      if (browser->deleting) return "Removing session…";
      if (!picker && browser->snapshot() && browser->snapshot()->catalog_only()) {
        const auto state = browser->snapshot()->state();
        if (state == State::Authenticating) {
          echo_hint_keyed_ = true;
          return "Esc close";
        }
        if (state == State::AuthenticationRequired) {
          echo_hint_keyed_ = true;
          return catalog_auth_methods().empty() ? "Esc close" : key_hints({"↑/↓ select", "Enter sign in", "Esc close"});
        }
      }
    }
    echo_hint_keyed_ = true;
    if (!picker) return key_hints({"Esc close"});
    const auto search_binding =
        std::ranges::find(keybindings_, CATALOG_SEARCH_BINDING, &NamedValues::value_type::second);
    const auto search_key = search_binding == keybindings_.end() ? "" : search_binding->first;
    const bool more = browser && !browser->waiting && browser->next_cursor;
    const bool edit_options = buffer_picker_->edit_options;
    const auto open = edit_options ? "Enter review options" : "Enter open";
    const auto choices = buffer_choices();
    const auto* choice = choices.empty() ? nullptr : &choices[selected_buffer_choice(choices)];
    const bool can_review_options = choice && (choice->saved || (choice->create && can_create_from_switcher()));
    const auto escape = keybindings_.contains("C-g") ? "Esc/C-g" : "Esc";
    if (catalog_filter_->search) {
      return key_hints({std::string(escape) + " exit search", choice ? open : "", "Tab scope",
                        more && !search_key.empty() ? search_key + " more" : "", choice ? "↑/↓ select" : "",
                        can_review_options && !edit_options ? "Shift-Enter options" : ""});
    }
    return key_hints({choice && (!choice->create || can_create_from_switcher()) ? open : "",
                      choice && choice->handle ? (settings_.vi_mode ? "d close" : "C-d close") : "",
                      choice && can_delete_choice(*choice) ? "D remove" : "",
                      choice && can_rename(*choice) ? "r rename" : "", can_create_from_switcher() ? "n new" : "",
                      !search_key.empty() ? search_key + " search" : "", "Esc close", "Tab scope",
                      can_review_options && !edit_options ? "e options" : "", "↑/↓ select"});
  }
  if (pane == Permission) {
    const auto* frame = rendered_permission_ ? &*rendered_permission_ : nullptr;
    if (!frame)
      return pane_height_ < 2 || terminal_size_().dimx < string_width("Permission request") ? "Enlarge terminal" : "";
    const auto& view = active_view();
    auto hint = std::string(view.permission_details ? "d summary" : "d details");
    if (frame->reviewed_subject < frame->subject_end) {
      hint = "PgUp/PgDn review request · " + hint;
    } else if (!frame->reviewed_rows.empty() && !frame->confirmable) {
      hint = "PgUp/PgDn review choice · " + hint;
    } else {
      hint = "↑/↓ select · Enter confirm · " + hint + " · PgUp/PgDn scroll";
    }
    if (session.protocol_version() == 2) hint += " · Esc dismiss";
    if (default_turn_cancel && session.can_cancel()) hint += " · C-c C-c stop turn";
    return hint;
  }
  const auto escape = keybindings_.contains("C-g") ? "Esc / C-g" : "Esc";
  if (pane == Url) {
    return context.interaction->url_review.reviewed ? "o open in browser · d decline · Esc cancel · PgUp/PgDn scroll"
                                                    : "PgDn review URL · d decline · Esc cancel";
  }
  if (pane == Form) {
    if (context.editor->inline_fields()) {
      echo_hint_keyed_ = true;
      return key_hints({"Tab field", "↑/↓ choice", "Space select", "PgUp/PgDn scroll", "Esc cancel"});
    }
    switch (context.editor->mode()) {
      case FormEditor::Mode::Review:
        return ((context.interaction && context.interaction->form_editor) || active_view().directory_editor ||
                active_view().workspace_editor || active_view().schedule_editor)
                   ? "↑/↓ select · Enter edit or submit · Del clear · Esc cancel"
                   : "↑/↓ select · Enter edit or insert · Del clear · Esc cancel";
      case FormEditor::Mode::Text:
        if (editing_primary_directory() && directory_choice_count())
          return std::format("↑/↓ select · Tab fill · Enter keep value · {} back · C-c cancel", escape);
        if (const auto field = context.editor->text_field(); field && field->multiline)
          return std::format("Enter keep value · C-j newline · {} back · C-c cancel", escape);
        return std::format("Enter keep value · {} back · C-c cancel", escape);
      case FormEditor::Mode::Choices:
        return "↑/↓ select · Space toggle multiple · Enter keep · Esc back";
    }
  }
  if (pane == AuthReview) {
    return context.interaction->auth_review->coverage.reviewed ? "y run sign-in · Esc cancel · PgUp/PgDn scroll"
                                                      : "PgDn review sign-in · Esc cancel";
  }
  if (pane == Closing) return {};
  if (pane == Config) {
    if (active_view().config_browser->choice) {
      return std::format("↑/↓ select · Enter apply · {} {}", escape, active_view().config_browser->direct ? "close" : "back");
    }
    if (!session.can_set_config()) {
      return std::format("{} close", escape);
    }
    return std::format("↑/↓ select · Enter open · {} close", escape);
  }
  if (pane == Tools) {
    const auto& browser = *active_view().tool_browser;
    const auto& target = browser.details ? browser.details : browser.selection;
    const bool stoppable =
        target && session.can_cancel_activity(*target) &&
        (!browser.background_only || (session.background() && std::ranges::contains(*session.background(), *target)));
    const auto keys = browser.details ? "PgUp/PgDn scroll" : "↑/↓ select · Enter inspect";
    return std::format("{} · {} {}{}", keys, escape, browser.details ? "back" : "close", stoppable ? " · x stop" : "");
  }
  if (pane == Links) {
    return std::format("↑/↓ select · Enter open · Tab {} · Esc back",
                       active_view().link_browser->all ? "current reply" : "entire conversation");
  }
  if (pane == Attachments) {
    return active_view().attachments.empty() ? std::format("{} close", escape)
                                             : std::format("↑/↓ select · Del/d remove · {} close", escape);
  }
  if (pane == Information) {
    const auto kind = information_view_->kind;
    if (kind == InformationView::Kind::Help || kind == InformationView::Kind::AgentCommands) {
      return std::format("{} close · Tab {} · ↑/↓ scroll · w copy", escape,
                         kind == InformationView::Kind::AgentCommands ? "local help" : "agent commands");
    }
    return std::format("{} close · ↑/↓ scroll · w copy", escape);
  }
  if (palette && layers.palette_mode == PaletteMode::FileMention) {
    if (mention_search_pending_) return "Searching files… · Esc cancel";
    if (mention_index_limited_) return "File index limit reached · type an explicit path for more · Esc cancel";
    return "↑/↓ select · Tab complete · Enter open or insert · Esc cancel · @@ insert @";
  }
  if (palette) return "↑/↓ select · Tab complete · Enter run · Esc close";
  if (vi_search_result_ && layers.transcript_searching) {
    return std::format("{}{}{} · n next · N previous", vi_search_forward_ ? "/" : "?",
                       display_text(vi_search_query_, false),
                       active_view().transcript.search_matched() ? "" : " (not found)");
  }
  if (layers.transcript_searching) return active_view().transcript.search_hint();
  if (layers.selecting_details) return std::format("↑/↓ select · Enter/Space toggle · {} back to prompt", escape);
  if (layers.history_searching) {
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

  auto hint = plan_summary();
  if (const auto pending = session.pending_prompt_count(); pending > 0) {
    append_echo_hint(hint, std::format("{} awaiting acceptance", pending));
  }
  if (const auto& work = session.background(); work && !work->empty()) {
    append_echo_hint(hint, std::format("{} background", work->size()));
    append_echo_hint(hint, "M-x background");
  }
  const auto& files = active_view().attachments;
  const auto links = std::ranges::count(files, "resource_link", &acp::Content::type);
  if (links > 0) append_echo_hint(hint, std::format("{} linked", links));
  if (const auto images = std::ssize(files) - links; images > 0)
    append_echo_hint(hint, std::format("{} attached", images));
  if (!files.empty()) append_echo_hint(hint, "M-x attachments");
  if (!active_view().transcript.following()) append_echo_hint(hint, "M-> follow new output");
  return hint;
}

}  // namespace mitten::tui
