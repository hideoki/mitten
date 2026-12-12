#include "tui_quota.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <ftxui/screen/string.hpp>
#include <ranges>
#include <string_view>
#include <utility>

#include "session_time.hpp"

namespace mitten::tui {
namespace {

constexpr int LABEL_WIDTH = 22;

bool is_currency(std::string_view unit) {
  return unit.size() == 3 && std::ranges::all_of(unit, [](char c) { return c >= 'A' && c <= 'Z'; });
}

// Shows at most two decimals and no trailing zeros, such as 118.5 or 50.
std::string number_text(double value) {
  auto text = std::format("{:.2f}", value);
  text.erase(text.find_last_not_of('0') + 1);
  if (text.ends_with('.')) text.pop_back();
  return text == "-0" ? "0" : text;
}

// A currency amount reads as money. Another unit follows the number, and an amount without a unit stays a number.
std::string bare_amount(double value, const std::optional<std::string>& unit) {
  return unit && is_currency(*unit) ? std::format("{:.2f}", value) : number_text(value);
}

std::string amount_text(double value, const std::optional<std::string>& unit) {
  const auto number = bare_amount(value, unit);
  return unit && !unit->empty() ? number + " " + display_text(*unit, false) : number;
}

// Names a window with one ISO 8601 component, such as PT5H or P7D. Other durations keep their ISO text.
std::string window_text(std::string_view window) {
  constexpr std::array<std::pair<std::string_view, std::string_view>, 7> UNITS{
      {{"Y", "year"}, {"M", "month"}, {"W", "week"}, {"D", "day"}, {"TH", "hour"}, {"TM", "minute"}, {"TS", "second"}}};
  if (window.size() >= 3 && window.front() == 'P') {
    const bool time = window[1] == 'T';
    const auto digits = window.substr(time ? 2 : 1);
    unsigned count = 0;
    const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), count);
    const auto designator = (time ? std::string("T") : std::string()) + std::string(end, digits.data() + digits.size());
    const auto unit = std::ranges::find(UNITS, designator, &std::pair<std::string_view, std::string_view>::first);
    if (error == std::errc{} && end != digits.data() && count > 0 && unit != UNITS.end()) {
      return std::format("{}-{} window", count, unit->second);
    }
  }
  return "window " + display_text(window, false);
}

std::string reset_text(const std::string& resets_at, std::time_t now) {
  const auto reset = activity_time(resets_at);
  if (!reset) return "resets " + display_text(resets_at, false);
  const auto seconds = static_cast<long long>(std::difftime(reset->first, now));
  // A reset time in the past means the agent has not sent a newer snapshot.
  if (seconds <= 0) return "reset time passed";
  const auto minutes = std::max(1LL, (seconds + 59) / 60);
  if (minutes < 60) return std::format("resets in {}m", minutes);
  if (minutes < 1440) return std::format("resets in {}h {}m", minutes / 60, minutes % 60);
  return std::format("resets in {}d {}h", minutes / 1440, minutes % 1440 / 60);
}

std::string age_text(std::int64_t received_at, std::time_t now) {
  const auto minutes = std::max<long long>(0, (static_cast<long long>(now) - received_at) / 60);
  if (minutes < 1) return "just now";
  if (minutes < 60) return std::format("{}m ago", minutes);
  if (minutes < 1440) return std::format("{}h ago", minutes / 60);
  return std::format("{}d ago", minutes / 1440);
}

// ACP asks clients to treat unknown pool states as unavailable.
std::string_view pool_state_text(std::string_view state) {
  if (state == "available") return "Available";
  if (state == "exhausted") return "Exhausted";
  return "Unavailable";
}

void labeled_row(std::vector<Row>& rows, std::string_view label, std::string_view value, int width, StyleRole role) {
  auto prefix = "  " + display_text(label, false);
  if (ftxui::string_width(prefix) > LABEL_WIDTH || width < LABEL_WIDTH + 24) {
    // Long labels and narrow views put the value below its label.
    rows.push_back({fit_head(prefix, width), StyleRole::Secondary});
    wrap(rows, value, width, role, "    ");
    return;
  }
  const auto label_bytes = prefix.size();
  prefix.append(LABEL_WIDTH + 2 - ftxui::string_width(prefix), ' ');
  const auto first = rows.size();
  wrap(rows, value, width, role, prefix);
  if (first < rows.size()) rows[first].spans.push_back({2, label_bytes - 2, StyleRole::Secondary});
}

}  // namespace

std::string quota_meter_text(const acp::QuotaMeter& meter, std::time_t now) {
  std::vector<std::string> parts;
  if (meter.used_percent) parts.push_back(number_text(*meter.used_percent) + "% used");
  if (meter.used && meter.limit) {
    parts.push_back(bare_amount(*meter.used, meter.unit) + " of " + amount_text(*meter.limit, meter.unit));
  } else if (meter.used) {
    parts.push_back(amount_text(*meter.used, meter.unit) + " used");
  } else if (meter.limit) {
    parts.push_back("limit " + amount_text(*meter.limit, meter.unit));
  }
  if (meter.remaining) parts.push_back(amount_text(*meter.remaining, meter.unit) + " left");
  if (meter.window) parts.push_back(window_text(*meter.window));
  if (meter.resets_at) parts.push_back(reset_text(*meter.resets_at, now));
  if (meter.status == "warning") parts.push_back("near limit");
  if (meter.status == "exceeded") parts.push_back("limit reached");
  if (parts.empty()) return "No values reported";
  std::string text = std::move(parts.front());
  for (auto& part : parts | std::views::drop(1)) text += " · " + part;
  return text;
}

void append_quota_rows(std::vector<Row>& rows, const std::optional<acp::QuotaStatus>& quota, int width,
                       std::time_t now) {
  if (!quota) {
    wrap(rows, "The agent does not report account quota.", width, StyleRole::Secondary);
    return;
  }
  if (quota->error) wrap(rows, "Could not read quota: " + *quota->error, width, StyleRole::Warning);
  if (!quota->pools) {
    if (quota->requesting) rows.push_back({"Reading account quota…", StyleRole::Secondary});
    return;
  }
  if (quota->pools->empty()) wrap(rows, "The agent reports no quota for this account.", width, StyleRole::Secondary);
  for (const auto& pool : *quota->pools) {
    if (!rows.empty()) rows.emplace_back();
    auto heading = display_text(pool.label.value_or(pool.pool_id), false);
    if (pool.state) {
      const auto state = pool_state_text(*pool.state);
      const auto offset = heading.size() + 3;
      heading += " · " + std::string(state);
      Row row{fit_head(std::move(heading), width), StyleRole::Heading};
      if (state != "Available" && offset < row.text.size()) {
        row.spans.push_back({offset, std::min(state.size(), row.text.size() - offset), StyleRole::Warning});
      }
      rows.push_back(std::move(row));
    } else {
      rows.push_back({fit_head(std::move(heading), width), StyleRole::Heading});
    }
    if (pool.description) wrap(rows, *pool.description, width, StyleRole::Secondary, "  ");
    for (const auto& meter : pool.meters) {
      const auto role = meter.status == "exceeded"  ? StyleRole::Error
                        : meter.status == "warning" ? StyleRole::Warning
                                                    : StyleRole::Plain;
      labeled_row(rows, meter.label.value_or(meter.meter_id), quota_meter_text(meter, now), width, role);
    }
    if (pool.url) labeled_row(rows, "Manage", *pool.url, width, StyleRole::Plain);
  }
  if (quota->received_at || quota->requesting) {
    rows.emplace_back();
    std::string footer = quota->received_at ? "Updated " + age_text(*quota->received_at, now) : std::string();
    if (quota->requesting) footer += footer.empty() ? "Refreshing…" : " · refreshing…";
    rows.push_back({std::move(footer), StyleRole::Secondary});
  }
}

}  // namespace mitten::tui
