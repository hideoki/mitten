#pragma once

#include <algorithm>
#include <ctime>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace mitten::tui {

inline std::optional<std::pair<std::time_t, std::string_view>> activity_time(
    const std::optional<std::string>& timestamp) {
  if (!timestamp) return {};
  const auto& value = *timestamp;
  std::tm wall{};
  const auto* tail = strptime(value.c_str(), "%Y-%m-%dT%H:%M:%S", &wall);
  if (!tail || tail - value.c_str() != 19) return {};
  const auto original = wall;
  const auto epoch = timegm(&wall);
  if (wall.tm_mday != original.tm_mday || wall.tm_mon != original.tm_mon || wall.tm_hour != original.tm_hour) return {};
  auto suffix = std::string_view(value).substr(19);
  std::string_view fraction;
  if (suffix.starts_with('.')) {
    const auto digits = suffix.find_first_not_of("0123456789", 1);
    if (digits == 1 || digits == std::string_view::npos) return {};
    fraction = suffix.substr(1, digits - 1);
    fraction = fraction.substr(0, fraction.find_last_not_of('0') + 1);
    suffix.remove_prefix(digits);
  }
  if (suffix == "Z" || suffix == "z") return std::pair{epoch, fraction};

  if (suffix.size() != 6 || (suffix[0] != '+' && suffix[0] != '-') || suffix[3] != ':' ||
      suffix.substr(1, 2).find_first_not_of("0123456789") != std::string_view::npos ||
      suffix.substr(4, 2).find_first_not_of("0123456789") != std::string_view::npos) {
    return {};
  }
  const int hours = (suffix[1] - '0') * 10 + suffix[2] - '0';
  const int minutes = (suffix[4] - '0') * 10 + suffix[5] - '0';
  if (hours >= 24 || minutes >= 60) return {};
  const int offset = 3600 * hours + 60 * minutes;
  return std::pair{epoch + (suffix[0] == '-' ? offset : -offset), fraction};
}

inline std::string relative_age(const std::optional<std::string>& timestamp, std::time_t now) {
  const auto activity = activity_time(timestamp);
  if (!activity) return std::string("-");
  const auto minutes = static_cast<long long>(std::max(0.0, std::difftime(now, activity->first)) / 60);
  if (minutes < 1) return std::string("now");
  if (minutes < 60) return std::format("{}m", minutes);
  if (minutes < 1440) return std::format("{}h", minutes / 60);
  if (minutes < 525600) return std::format("{}d", minutes / 1440);
  return std::format("{}y", minutes / 525600);
}

}  // namespace mitten::tui
