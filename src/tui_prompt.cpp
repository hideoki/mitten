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
#include "tui_glyphs.hpp"

namespace mitten::tui {
namespace {

using namespace ftxui;
using Clock = std::chrono::steady_clock;

const acp::ConfigOption* config_option(const std::vector<acp::ConfigOption>& options, std::string_view category) {
  const auto categorized =
      std::ranges::find_if(options, [category](const auto& option) { return option.category == category; });
  if (categorized != options.end()) return &*categorized;
  if (category != "model" && category != "mode") return nullptr;
  const auto legacy = std::ranges::find_if(
      options, [category](const auto& option) { return !option.category && option.id == category; });
  return legacy == options.end() ? nullptr : &*legacy;
}

std::string config_label(const acp::ConfigOption* option) {
  if (!option) return {};
  const auto choice = std::ranges::find(option->choices, option->current, &acp::ConfigChoice::value);
  if (choice != option->choices.end() && !choice->name.empty()) return display_text(choice->name, false);
  if (const auto* value = std::get_if<std::string>(&option->current)) return display_text(*value, false);
  return {};
}

// A boolean speed option reads as a feature toggle, so show only its name while enabled.
std::string speed_label(const acp::ConfigOption* option) {
  if (!option) return {};
  if (const auto* enabled = std::get_if<bool>(&option->current)) {
    return *enabled ? display_text(option->name, false) : std::string{};
  }
  auto label = config_label(option);
  return label.empty() ? label : display_text(option->name, false) + " " + label;
}

struct FittedDirectory {
  std::string directory;
  std::string branch;
};

FittedDirectory fit_directory(std::string directory, const std::string& branch, int width) {
  std::string suffix;
  if (!branch.empty() && width >= 8) {
    const int branch_width = width - string_width(directory) - 3;
    suffix = " [" + fit_head(branch, std::max(branch_width, width / 2 - 3)) + "]";
    width -= string_width(suffix);
  }
  if (directory.starts_with("~/") && width >= 5 && string_width(directory) > width) {
    return {"~/" + fit_tail(directory.substr(2), width - 2), std::move(suffix)};
  }
  return {fit_tail(std::move(directory), width), std::move(suffix)};
}

std::span<const std::string_view> spinner_frames(SpinnerType type) {
  switch (type) {
    case SpinnerType::Braille:
      return glyph::SPINNER_BRAILLE;
    case SpinnerType::Line:
      return glyph::SPINNER_LINE;
    case SpinnerType::Circle:
      return glyph::SPINNER_CIRCLE;
  }
  return glyph::SPINNER_BRAILLE;
}

std::string_view spinner_frame(SpinnerType type, Clock::time_point now) {
  const auto frames = spinner_frames(type);
  return frames[(now.time_since_epoch() / SPINNER_INTERVAL) % frames.size()];
}

constexpr int ACTIVITY_LENGTH = 4;

int activity_position(int width, Clock::time_point now) {
  const int travel = width - ACTIVITY_LENGTH;
  if (travel <= 0) return -1;
  const auto step = now.time_since_epoch() / SEPARATOR_INTERVAL % (2 * travel);
  return static_cast<int>(std::min(step, 2 * travel - step));
}

Element rule(int width, std::string_view glyph, StyleRole role) {
  std::string line;
  line.reserve(glyph.size() * width);
  for (int column = 0; column < width; ++column) line += glyph;
  return text(std::move(line)) | style(role);
}

std::string elapsed_label(const std::optional<acp::TurnTiming>& timing, Clock::time_point now) {
  if (!timing) return {};
  using namespace std::chrono;
  const auto seconds_elapsed = duration_cast<seconds>(timing->finished_at.value_or(now) - timing->started_at).count();
  const auto hours = seconds_elapsed / 3600;
  const auto minutes = seconds_elapsed / 60 % 60;
  const auto seconds = seconds_elapsed % 60;
  if (hours > 0) return std::format("{}h {}m {}s", hours, minutes, seconds);
  if (minutes > 0) return std::format("{}m {}s", minutes, seconds);
  return std::format("{}s", seconds);
}

Element render_hint_text(std::string_view hint, bool keyed, std::string_view separator) {
  if (!keyed || hint.empty()) return text(std::string(hint));
  Elements parts;
  if (hint.starts_with(separator)) {
    parts.push_back(text(std::string(separator)) | style(StyleRole::HintDescription));
    hint.remove_prefix(separator.size());
  }
  while (!hint.empty()) {
    const auto sep = hint.find(separator);
    const auto item = hint.substr(0, sep);
    const auto space = item.find(' ');
    if (space == std::string_view::npos) {
      parts.push_back(text(std::string(item)));
    } else {
      parts.push_back(text(std::string(item.substr(0, space))));
      parts.push_back(text(std::string(item.substr(space))) | style(StyleRole::HintDescription));
    }
    if (sep == std::string_view::npos) break;
    parts.push_back(text(std::string(separator)) | style(StyleRole::HintDescription));
    hint.remove_prefix(sep + separator.size());
  }
  return hbox(std::move(parts));
}

}  // namespace

Tui::Separator Tui::prompt_separator() const {
  const auto& session = active_session();
  if (session.agent_stopped() || session.cancel_timed_out() || session.state() == State::Failed)
    return {glyph::PROMPT_ERROR, StyleRole::Error, {}};
  if (active_view().waiting() || active_view().auth_review || session.catalog_elicitation() ||
      session.needs_root_review() || session.status() == "Waiting for action")
    return {glyph::PROMPT_WAITING, StyleRole::Warning, {}};
  switch (session.state()) {
    case State::Cancelling:
      return {glyph::PROMPT_TRANSITION, StyleRole::Secondary, StyleRole::Warning};
    case State::Running:
      return {glyph::PROMPT_HEADER_SEPARATOR, StyleRole::Secondary, StyleRole::PromptActivity};
    case State::Ready:
    case State::Closed:
      return {glyph::PROMPT_HEADER_SEPARATOR, StyleRole::Secondary, {}};
    default:
      return {glyph::PROMPT_TRANSITION, StyleRole::Secondary, StyleRole::Action};
  }
}

Element Tui::Separator::render(int width, int position) const {
  if (position < 0 || !highlight) return rule(width, glyph, base);
  return hbox({rule(position, glyph, base), rule(ACTIVITY_LENGTH, glyph, *highlight),
               rule(width - position - ACTIVITY_LENGTH, glyph, base)});
}

Element Tui::Spinner::render(std::string_view frame) const {
  auto marker = text(std::string(frame)) | style(StyleRole::Spinner);
  if (selected) marker |= style(StyleRole::Selection);
  return marker;
}

Element Tui::render_spinner(Spinner spinner) {
  if (spinners_.empty()) drawn_spinner_ = spinner_frame(settings_.spinner_type, Clock::now());
  auto& target = spinners_.emplace_back(std::move(spinner));
  return target.render(drawn_spinner_) | reflect(target.box);
}

void Tui::draw_prompt_updates() {
  if (!tick_display_) return;
  const auto [columns, lines] = terminal_size_();
  if (columns != screen_.dimx() || lines != screen_.dimy() || !screen_.GetSelection().empty()) return;

  // Batch the visible cell updates without moving the input cursor or invalidating the transcript.
  std::string output;
  const auto visible = [&](const Box& box) {
    return !box.IsEmpty() && Box::Intersection(box, prefix_hint_box_).IsEmpty();
  };
  const auto box_width = [](const Box& box) { return box.x_max - box.x_min + 1; };
  const auto draw = [&](const Box& box, const Element& element) {
    Screen cells(box_width(box), 1);
    Render(cells, element);
    output += std::format("\033[{};{}H{}", box.y_min + 1, box.x_min + 1, cells.ToString());
  };

  const auto now = Clock::now();
  if (visible(activity_box_)) {
    const int width = box_width(activity_box_);
    const int position = activity_position(width, now);
    if (position != drawn_activity_) draw(activity_box_, separator_.render(width, position));
    drawn_activity_ = position;
  }
  if (visible(echo_box_)) {
    const auto elapsed = elapsed_label(active_session().turn_timing(), now);
    if (elapsed != drawn_elapsed_) draw(echo_box_, render_echo_line(box_width(echo_box_), elapsed));
    drawn_elapsed_ = elapsed;
  }
  if (const auto frame = spinner_frame(settings_.spinner_type, now); frame != drawn_spinner_) {
    for (const auto& spinner : spinners_) {
      if (visible(spinner.box)) draw(spinner.box, spinner.render(frame));
    }
    drawn_spinner_ = frame;
  }
  if (!output.empty()) std::cout << "\033[?2026h\0337" << output << "\0338\033[?2026l" << std::flush;
}

Element Tui::render_prompt_header(int width, Clock::time_point now) {
  const auto* home = std::getenv("HOME");
  auto directory = display_text(abbreviate_home(active_session().cwd(), home ? home : ""), false);
  const auto branch = display_text(git_branch_status_.branch(), false);
  const auto context = context_label();
  const int context_width = string_width(context);
  const bool show_context = context_width > 0 && width >= context_width + 12;
  const int available = width - (show_context ? context_width + 1 : 0);
  const bool show_rule = available >= 8;
  const int reserved = show_rule ? std::max(ACTIVITY_LENGTH + 2, available / 5) : 0;
  const auto fitted = fit_directory(std::move(directory), branch, available - reserved);

  Elements row;
  const int directory_width = string_width(fitted.directory) + string_width(fitted.branch);
  if (!fitted.directory.empty()) row.push_back(text(fitted.directory) | style(StyleRole::WorkingDirectory));
  if (!fitted.branch.empty()) row.push_back(text(fitted.branch) | style(StyleRole::GitBranch));
  if (show_rule) {
    if (directory_width > 0) row.push_back(text(" "));
    const int rule_width = available - directory_width - (directory_width > 0 ? 1 : 0);
    separator_ = prompt_separator();
    drawn_activity_ = separator_.highlight ? activity_position(rule_width, now) : -1;
    auto track = separator_.render(rule_width, drawn_activity_);
    if (separator_.highlight) track |= reflect(activity_box_);
    row.push_back(std::move(track));
  }
  if (show_context) row.push_back(text(" " + context));
  return hbox(std::move(row));
}

Element Tui::render_settings_line(int width) const {
  static constexpr std::array MODE_FIELDS{
      std::pair{"permission", StyleRole::SettingsReview},
      std::pair{"mode", StyleRole::SettingsReview},
      std::pair{"collaboration_mode", StyleRole::Plain},
  };
  static constexpr std::array MODEL_FIELDS{
      std::pair{"model", StyleRole::SettingsModel},
      std::pair{"thought_level", StyleRole::SettingsModel},
      std::pair{"speed", StyleRole::SettingsSpeed},
  };
  const auto& options = active_session().config_options();
  auto name = agent_display_name();
  const int left_reserve = std::min(12, string_width(name));
  const int right_limit = std::max(0, width - left_reserve - 2);
  Elements right;
  int right_width = 0;
  for (const auto& [category, role] : MODE_FIELDS) {
    auto label = config_label(config_option(options, category));
    if (right.empty()) label = fit_head(std::move(label), right_limit);
    if (label.empty()) continue;
    const int label_width = string_width(label);
    if (!right.empty()) {
      if (right_width + 2 + label_width > right_limit) continue;
      right.push_back(text("  "));
      right_width += 2;
    }
    right_width += label_width;
    right.push_back(text(std::move(label)) | style(role));
  }
  const int left_limit = width - (right.empty() ? 0 : right_width + 2);
  name = fit_head(std::move(name), left_limit);
  int left_width = string_width(name);
  Elements row{text(std::move(name)) | style(StyleRole::SettingsAgent)};
  bool have_setting = false;
  for (const auto& [category, role] : MODEL_FIELDS) {
    const auto* option = config_option(options, category);
    auto label = role == StyleRole::SettingsSpeed ? speed_label(option) : config_label(option);
    if (label.empty()) continue;
    const auto separator = have_setting ? " " : std::format(" {} ", glyph::SETTINGS_SEPARATOR);
    const int field_width = string_width(separator) + string_width(label);
    if (left_width + field_width > left_limit) continue;
    left_width += field_width;
    row.push_back(text(separator));
    row.push_back(text(std::move(label)) | style(role));
    have_setting = true;
  }
  row.push_back(filler());
  if (!right.empty()) row.push_back(hbox(std::move(right)));
  return hbox(std::move(row));
}

Element Tui::render_echo(int width, const ViewContext& context, Clock::time_point now) {
  const auto& session = *context.session;
  const bool stopped = context.layers.agent_stopped || session.cancel_timed_out();
  echo_mode_ = context.layers.input_target() == ViewSurface::Prompt && !context.layers.selecting_details
                   ? vi_mode_label()
                   : std::string{};
  echo_hint_ = view_hint(context);
  const auto status = session.status();
  const bool routine = status == "Ready" || status == "Ready · cancelled" || status == "Ready · canceled" ||
                       status == "Running" || status == "Cancelling" ||
                       session.state() == State::Starting || session.state() == State::CreatingSession ||
                       session.state() == State::LoadingSession || status == "Updating settings" ||
                       status == "Closing session" || status == "Deleting session" || status == "Waiting for action" ||
                       status == "Waiting for agent";
  echo_status_ = routine && !stopped ? std::string{} : display_text(status, false);
  echo_status_priority_ = !context.layers.quit_confirmation &&
                          (stopped || session.state() == State::Cancelling || session.state() == State::Failed ||
                           session.status().starts_with("Ready · "));
  drawn_elapsed_ = elapsed_label(session.turn_timing(), now);
  auto echo = render_echo_line(width, drawn_elapsed_);
  if (!drawn_elapsed_.empty()) echo |= reflect(echo_box_);
  return echo;
}

Element Tui::render_echo_line(int width, std::string_view elapsed) const {
  const int elapsed_width = string_width(std::string(elapsed));
  const bool show_elapsed = elapsed_width > 0 && width >= elapsed_width + 3;
  const int mode_width = echo_mode_.empty() ? 0 : string_width(echo_mode_) + 2;
  const int row_width = width - (show_elapsed ? elapsed_width + 2 : 0) - mode_width;
  const auto separator = std::format(" {} ", glyph::ECHO_SEPARATOR);
  const int separator_width = string_width(separator);
  constexpr int NOTICE_GAP = 2;
  const bool show_status = echo_hint_.empty() || echo_status_priority_ ||
                           string_width(echo_status_) + separator_width + string_width(echo_hint_) <= row_width;
  auto status = show_status ? fit_head(echo_status_, row_width) : std::string{};
  const int hint_width = row_width - string_width(status) - (status.empty() ? 0 : separator_width);
  auto hint = fit_head(echo_hint_, hint_width);
  if (!hint.empty() && !status.empty()) hint.insert(0, separator);
  // The active buffer's status and hint keep their space. The notice only uses what remains.
  const auto notice = background_notice(row_width - string_width(status) - string_width(hint) - NOTICE_GAP);
  Elements notice_parts;
  if (notice.width()) notice_parts.push_back(text(std::string(NOTICE_GAP, ' ')));
  if (!notice.waiting.empty()) notice_parts.push_back(text(notice.waiting) | style(StyleRole::Warning, true));
  if (!notice.waiting.empty() && !notice.completed.empty()) notice_parts.push_back(text(separator));
  if (!notice.completed.empty()) {
    notice_parts.push_back(text(notice.completed) | style(StyleRole::ActivitySucceeded, true));
  }
  return hbox({text(echo_mode_.empty() ? std::string{} : echo_mode_ + "  ") | bold,
               text(std::move(status)) | style(StyleRole::EchoStatus),
               render_hint_text(hint, echo_hint_keyed_, separator), filler(), hbox(std::move(notice_parts)),
               text(show_elapsed ? std::string(NOTICE_GAP, ' ') + std::string(elapsed) : std::string{}) |
                   style(StyleRole::Secondary)});
}

}  // namespace mitten::tui
