#include <algorithm>
#include <ctime>
#include <utility>

#include "tui_app.hpp"

namespace mitten::tui {
namespace {

constexpr std::size_t RECENT_LIMIT = 5;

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

}  // namespace

void Tui::update_welcome(std::optional<std::vector<acp_v1::SessionInfo>> sessions) {
  if (!active_view().welcome) return;
  if (!active_view().transcript.empty()) {
    active_view().welcome.reset();
    return;
  }
  if (!active_view().welcome->requested && active_session().state() == State::Ready) {
    active_view().welcome->requested = true;
    report_session_result(manager_.list_recent_sessions(active_session().target()));
  }
  if (!sessions) return;

  std::stable_sort(sessions->begin(), sessions->end(),
                   [](const auto& left, const auto& right) { return activity_time(left) > activity_time(right); });
  for (auto& session : *sessions) {
    if (session.session_id == active_session().session_id() ||
        std::ranges::contains(active_view().welcome->sessions, session.session_id, &acp_v1::SessionInfo::session_id)) {
      continue;
    }
    active_view().welcome->sessions.push_back(std::move(session));
    if (active_view().welcome->sessions.size() == RECENT_LIMIT) break;
  }
}

bool Tui::handle_welcome(const ftxui::Event& event) {
  using ftxui::Event;
  if (!active_view().welcome || active_view().welcome->sessions.empty() || active_session().state() != State::Ready || !draft_.empty() ||
      !active_view().attachments.empty() || event.is_mouse()) {
    return false;
  }
  auto& view = *active_view().welcome;
  if (event == Event::ArrowUp || event == Event::ArrowDown) {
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

ftxui::Element Tui::render_welcome(int width) const {
  const auto quit = std::ranges::find_if(keybindings_, [](const auto& binding) { return binding.second == "quit"; });
  const auto quit_key = quit == keybindings_.end() ? "M-x quit" : quit->first;
  std::vector<Row> rows{{"mitten", ACCENT, true}, {quit_key + "  Quit", MUTED}, {"M-x help  Help", MUTED}};
  int selected = -1;
  if (!active_handle_) {
    rows.push_back({"No open sessions", MUTED});
    rows.push_back({"M-x new-session  Start a conversation", MUTED});
  }
  if (!active_view().welcome->sessions.empty()) {
    rows.push_back({});
    rows.push_back({"Recent sessions", ACCENT, true});
    if (active_view().welcome->selected) selected = static_cast<int>(rows.size()) + *active_view().welcome->selected;
    for (const auto& session : active_view().welcome->sessions) {
      const auto& title = session.title && !session.title->empty() ? *session.title : session.session_id;
      rows.push_back({fit_head(display_text(title, false), width)});
    }
  }
  return render_menu(rows, pane_height_, selected);
}

}  // namespace mitten::tui
