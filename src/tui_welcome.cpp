#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <utility>

#include "build_info.hpp"
#include "tui_app.hpp"

namespace mitten::tui {
namespace {

constexpr std::size_t RECENT_LIMIT = 5;

bool opening_session(State state) {
  return state == State::Starting || state == State::CreatingSession || state == State::LoadingSession;
}

std::optional<std::pair<std::time_t, std::string_view>> activity_time(const acp_v1::SessionInfo& session) {
  if (!session.updated_at) return {};
  const auto& value = *session.updated_at;
  std::tm wall{};
  const auto* tail = strptime(value.c_str(), "%Y-%m-%dT%H:%M:%S", &wall);
  if (!tail || tail - value.c_str() != 19) return {};
  auto suffix = std::string_view(value).substr(19);
  std::string_view fraction;
  if (suffix.starts_with('.')) {
    const auto digits = suffix.find_first_not_of("0123456789", 1);
    if (digits == 1 || digits == std::string_view::npos) return {};
    fraction = suffix.substr(1, digits - 1);
    fraction = fraction.substr(0, fraction.find_last_not_of('0') + 1);
    suffix.remove_prefix(digits);
  }
  if (suffix == "Z" || suffix == "z") return std::pair{timegm(&wall), fraction};

  if (suffix.size() != 6 || (suffix[0] != '+' && suffix[0] != '-') || suffix[3] != ':' ||
      suffix.substr(1, 2).find_first_not_of("0123456789") != std::string_view::npos ||
      suffix.substr(4, 2).find_first_not_of("0123456789") != std::string_view::npos) {
    return {};
  }
  const int hours = (suffix[1] - '0') * 10 + suffix[2] - '0';
  const int minutes = (suffix[4] - '0') * 10 + suffix[5] - '0';
  if (hours >= 24 || minutes >= 60) return {};
  const int offset = 3600 * hours + 60 * minutes;
  return std::pair{timegm(&wall) + (suffix[0] == '-' ? offset : -offset), fraction};
}

std::string last_activity(const acp_v1::SessionInfo& session) {
  const auto activity = activity_time(session);
  if (!activity) return {};
  std::tm utc{};
  char time[32];
  if (!gmtime_r(&activity->first, &utc) || std::strftime(time, sizeof(time), "%Y-%m-%d %H:%MZ", &utc) == 0) return {};
  return time;
}

}  // namespace

void Tui::update_welcome(BufferView& view, std::optional<std::vector<acp_v1::SessionInfo>> sessions) {
  auto& welcome = view.welcome;
  const auto& snapshot = *view.snapshot;
  if (!welcome || !snapshot.target().handle || !snapshot.awaiting_first_prompt()) return;
  const auto generation = snapshot.target().generation;
  if (welcome->generation != generation) {
    welcome.emplace();
    welcome->generation = generation;
  }
  if (!welcome->requested && &view == &active_view() && snapshot.state() == State::Ready) {
    welcome->requested = true;
    report_session_result(manager_.list_recent_sessions(snapshot.target()));
  }
  if (!welcome || !sessions) return;

  std::stable_sort(sessions->begin(), sessions->end(),
                   [](const auto& left, const auto& right) { return activity_time(left) > activity_time(right); });
  for (auto& session : *sessions) {
    if (session.session_id == snapshot.session_id() ||
        std::ranges::contains(welcome->sessions, session.session_id, &acp_v1::SessionInfo::session_id)) {
      continue;
    }
    welcome->sessions.push_back(std::move(session));
    if (welcome->sessions.size() == RECENT_LIMIT) break;
  }
}

bool Tui::handle_welcome(const ftxui::Event& event) {
  using ftxui::Event;
  if (!active_view().welcome || active_view().welcome->sessions.empty() || !active_session().awaiting_first_prompt() ||
      active_session().state() != State::Ready || !draft_.empty() || !active_view().attachments.empty() || event.is_mouse()) {
    return false;
  }
  auto& view = *active_view().welcome;
  if (event == Event::ArrowUp || event == Event::ArrowDown || event == Event::CtrlP || event == Event::CtrlN) {
    view.selected =
        view.selected ? move_selection(event, *view.selected, static_cast<int>(view.sessions.size()), 1) : 0;
    return true;
  }
  const auto selected = std::exchange(view.selected, std::nullopt);
  if (!selected) return false;
  if (event == Event::Return) {
    open_saved(view.sessions[*selected], false);
    return true;
  }
  return event == Event::Escape;
}

bool Tui::showing_session_intro() const {
  if (!active_handle_) return active_view().welcome.has_value();
  if (!active_view().transcript.empty() || active_session().agent_stopped()) return false;
  const auto state = active_session().state();
  return opening_session(state) ||
         (active_session().awaiting_first_prompt() && (state == State::Ready || state == State::SettingConfig));
}

ftxui::Element Tui::render_session_intro(int width) const {
  using ftxui::string_width;
  const auto& snapshot = active_session();
  const auto& welcome = active_view().welcome;
  const bool opening = opening_session(snapshot.state());
  const auto shortcut = [&](std::string_view command) {
    const auto binding = std::ranges::find(keybindings_, command, [](const auto& entry) { return entry.second; });
    return binding == keybindings_.end() ? "M-x " + std::string(command) : binding->first;
  };
  std::vector<Row> rows;
  const auto heading = welcome ? "mitten v" + std::string(app_version()) : opening ? "Opening session" : "New session";
  rows.push_back({fit_head(heading, width), StyleRole::Heading});

  if (!active_handle_) rows.push_back({"No open sessions", StyleRole::Secondary});
  if (opening) rows.push_back({fit_head(display_text(snapshot.status(), false), width), StyleRole::Secondary});
  if (welcome && active_handle_ && !opening) {
    rows.push_back({});
    rows.push_back({"New session", StyleRole::Heading});
  }

  const auto info = [&](std::string_view label, std::string_view value, bool keep_end = false) {
    const int label_width = std::min(20, std::max(0, (width - 2) / 2));
    auto name = fit_head(display_text(label, false), label_width);
    auto content = display_text(value, false);
    const auto remaining = width - label_width - 2;
    if (remaining < 1) return;
    name.append(label_width - string_width(name) + 2, ' ');
    name += keep_end ? fit_tail(std::move(content), remaining) : fit_head(std::move(content), remaining);
    rows.push_back({std::move(name)});
  };
  const auto agent = snapshot.agent().empty() && command_.preset_name ? *command_.preset_name : agent_name(snapshot);
  info("Agent", agent);
  const bool protocol_known = active_handle_ && snapshot.state() != State::Starting;
  auto protocol = "ACP v" + std::to_string(protocol_known ? snapshot.protocol_version() : settings_.acp_version);
  if (!protocol_known) protocol += " (configured)";
  info("Protocol", protocol);
  const auto* home = std::getenv("HOME");
  info("Directory", abbreviate_home(snapshot.cwd(), home ? home : ""), true);

  const auto hint_row = [&](std::string key, std::string_view description) {
    if (string_width(key) >= width) {
      rows.push_back({fit_head(std::move(key), width), StyleRole::HelpCommand});
      return;
    }
    Row row{.text = fit_head(key + "  " + std::string(description), width), .role = StyleRole::HintDescription};
    if (!key.empty()) row.spans.push_back({0, key.size(), StyleRole::HelpCommand});
    rows.push_back(std::move(row));
  };

  if (!opening && !snapshot.config_options().empty()) {
    for (const auto& option : snapshot.config_options()) {
      const auto choice = std::ranges::find(option.choices, option.current, &acp_v1::ConfigChoice::value);
      if (choice != option.choices.end() && !option.name.empty() && !choice->name.empty()) info(option.name, choice->name);
    }
    hint_row(shortcut(local_command(LocalCommandId::SessionSettings).name), "Configure session");
  }

  int selected = -1;
  if (welcome && !opening) {
    rows.push_back({});
    if (!active_handle_) hint_row("M-x new-session", "Start a conversation");
    hint_row(shortcut("switch-session"), "Browse sessions");
    hint_row("M-x", "Commands");
    hint_row("M-x help", "Help");
  }
  if (welcome && snapshot.state() == State::Ready && !welcome->sessions.empty()) {
    rows.push_back({});
    rows.push_back({"Recent sessions", StyleRole::Heading});
    if (welcome->selected) selected = static_cast<int>(rows.size()) + *welcome->selected;
    for (const auto& session : welcome->sessions) {
      const auto& title = session.title && !session.title->empty() ? *session.title : session.session_id;
      auto label = display_text(title, false);
      const auto activity = last_activity(session);
      const int activity_width = string_width(activity);
      std::optional<std::size_t> activity_offset;
      if (!activity.empty() && width >= activity_width + 12) {
        label = fit_head(std::move(label), width - activity_width - 2);
        label.append(width - activity_width - string_width(label), ' ');
        activity_offset = label.size();
        label += activity;
      }
      Row row{.text = fit_head(std::move(label), width)};
      if (activity_offset && *activity_offset < row.text.size()) {
        row.spans.push_back({*activity_offset, row.text.size() - *activity_offset, StyleRole::SettingsModel});
      }
      rows.push_back(std::move(row));
    }
  }
  return render_menu(rows, pane_height_, selected);
}

}  // namespace mitten::tui
