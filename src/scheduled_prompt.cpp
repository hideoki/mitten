#include "scheduled_prompt.hpp"

#include <algorithm>
#include <charconv>
#include <ctime>
#include <ranges>
#include <span>
#include <tuple>

namespace mitten {

namespace {

constexpr std::string_view FORMAT_HINT = "Enter HH:MM or YYYY-MM-DD HH:MM, optionally with :SS";

std::optional<int> read_number(std::string_view text, std::size_t min_digits, std::size_t max_digits) {
  if (text.size() < min_digits || text.size() > max_digits) return std::nullopt;
  if (!std::ranges::all_of(text, [](char ch) { return ch >= '0' && ch <= '9'; })) return std::nullopt;
  int value{};
  std::from_chars(text.data(), text.data() + text.size(), value);
  return value;
}

std::tm local_time(ScheduleClock::time_point at) {
  const auto seconds = ScheduleClock::to_time_t(at);
  std::tm local{};
  localtime_r(&seconds, &local);
  return local;
}

// Returns every instant with these local fields, earliest first: none for a time skipped by a daylight saving change,
// and two for a time repeated when the clocks go back.
std::vector<ScheduleClock::time_point> make_local(int year, int month, int day, int hour, int minute, int second = 0) {
  std::vector<ScheduleClock::time_point> instants;
  // mktime() with tm_isdst = -1 may pick either occurrence of a repeated time, so try both offsets explicitly.
  for (const int dst : {1, 0}) {
    std::tm fields{};
    fields.tm_year = year - 1900;
    fields.tm_mon = month - 1;
    fields.tm_mday = day;
    fields.tm_hour = hour;
    fields.tm_min = minute;
    fields.tm_sec = second;
    fields.tm_isdst = dst;
    const auto seconds = std::mktime(&fields);
    if (seconds == static_cast<std::time_t>(-1)) continue;
    const auto at = ScheduleClock::from_time_t(seconds);
    // mktime() normalizes invalid dates and shifts times that the offset does not apply to, so read the result back.
    const auto check = local_time(at);
    if (check.tm_year != year - 1900 || check.tm_mon != month - 1 || check.tm_mday != day || check.tm_hour != hour ||
        check.tm_min != minute || check.tm_sec != second)
      continue;
    if (!std::ranges::contains(instants, at)) instants.push_back(at);
  }
  std::ranges::sort(instants);
  return instants;
}

// The earliest of `instants` after `now`.
std::optional<ScheduleClock::time_point> first_after(std::span<const ScheduleClock::time_point> instants,
                                                     ScheduleClock::time_point now) {
  const auto found = std::ranges::find_if(instants, [&](auto at) { return at > now; });
  return found == instants.end() ? std::nullopt : std::optional(*found);
}

std::string format_local(ScheduleClock::time_point at, const char* format) {
  const auto local = local_time(at);
  char text[64];
  const auto size = std::strftime(text, sizeof(text), format, &local);
  return std::string(text, size);
}

}  // namespace

std::expected<ScheduleClock::time_point, std::string> parse_schedule_time(std::string_view text,
                                                                          ScheduleClock::time_point now) {
  constexpr std::string_view blank = " \t\r\n";
  const auto first = text.find_first_not_of(blank);
  if (first == std::string_view::npos) return std::unexpected(std::string(FORMAT_HINT));
  text = text.substr(first, text.find_last_not_of(blank) - first + 1);

  std::optional<std::tuple<int, int, int>> date;
  if (const auto space = text.find_first_of(" \t"); space != std::string_view::npos) {
    const auto day = text.substr(0, space);
    text = text.substr(text.find_first_not_of(" \t", space));
    const auto year =
        day.size() == 10 && day[4] == '-' && day[7] == '-' ? read_number(day.substr(0, 4), 4, 4) : std::nullopt;
    const auto month = year ? read_number(day.substr(5, 2), 2, 2) : std::nullopt;
    const auto mday = month ? read_number(day.substr(8, 2), 2, 2) : std::nullopt;
    if (!mday) return std::unexpected(std::string(FORMAT_HINT));
    date.emplace(*year, *month, *mday);
  }
  const auto colon = text.find(':');
  const auto hour = colon == std::string_view::npos ? std::nullopt : read_number(text.substr(0, colon), 1, 2);
  const auto rest = hour ? text.substr(colon + 1) : std::string_view{};
  const auto seconds_colon = rest.find(':');
  const auto minute = hour ? read_number(rest.substr(0, seconds_colon), 2, 2) : std::nullopt;
  const auto second = seconds_colon == std::string_view::npos ? std::optional<int>(0)
                                                              : read_number(rest.substr(seconds_colon + 1), 2, 2);
  if (!minute || !second) return std::unexpected(std::string(FORMAT_HINT));
  if (*hour > 23 || *minute > 59 || *second > 59)
    return std::unexpected("Enter an hour from 00 to 23 and minutes and seconds from 00 to 59");

  if (date) {
    const auto [year, month, day] = *date;
    if (make_local(year, month, day, 12, 0).empty()) return std::unexpected("Enter a valid date");
    const auto instants = make_local(year, month, day, *hour, *minute, *second);
    if (instants.empty()) return std::unexpected("That time does not exist in the local time zone");
    const auto at = first_after(instants, now);
    if (!at) return std::unexpected("Choose a time in the future");
    return *at;
  }
  // The earliest future occurrence of the time of day: today if it is still ahead, otherwise the next day on which it
  // exists. A repeated time resolves to its first occurrence that is still ahead.
  const auto today = local_time(now);
  for (int offset = 0; offset < 3; ++offset) {
    std::tm day = today;
    day.tm_mday += offset;
    day.tm_hour = 12;
    day.tm_min = day.tm_sec = 0;
    day.tm_isdst = -1;
    const auto noon = std::mktime(&day);
    if (noon == static_cast<std::time_t>(-1)) break;
    const auto normalized = local_time(ScheduleClock::from_time_t(noon));
    const auto instants =
        make_local(normalized.tm_year + 1900, normalized.tm_mon + 1, normalized.tm_mday, *hour, *minute, *second);
    if (const auto at = first_after(instants, now)) return *at;
  }
  return std::unexpected("That time does not exist in the local time zone");
}

// Seconds appear only when they were given, which keeps the usual minute form short.
std::string schedule_time_value(ScheduleClock::time_point at) {
  return format_local(at, local_time(at).tm_sec ? "%Y-%m-%d %H:%M:%S" : "%Y-%m-%d %H:%M");
}

std::string schedule_time_label(ScheduleClock::time_point at) {
  // The zone abbreviation tells the two occurrences of a repeated hour apart.
  return format_local(at, local_time(at).tm_sec ? "%a %Y-%m-%d %H:%M:%S %Z" : "%a %Y-%m-%d %H:%M %Z");
}

void PromptSchedule::set(ScheduledPrompt prompt) {
  const auto handle = prompt.handle;
  prompts_.insert_or_assign(handle, std::move(prompt));
}

const ScheduledPrompt* PromptSchedule::find(SessionHandle handle) const {
  const auto found = prompts_.find(handle);
  return found == prompts_.end() ? nullptr : &found->second;
}

std::optional<ScheduledPrompt> PromptSchedule::cancel(SessionHandle handle) {
  auto node = prompts_.extract(handle);
  if (!node) return std::nullopt;
  return std::move(node.mapped());
}

void PromptSchedule::cancel_if(const std::function<bool(const ScheduledPrompt&)>& cancelled) {
  std::erase_if(prompts_, [&](const auto& entry) { return cancelled(entry.second); });
}

std::optional<ScheduleClock::time_point> PromptSchedule::next() const {
  if (prompts_.empty()) return std::nullopt;
  return std::ranges::min(prompts_ | std::views::values | std::views::transform(&ScheduledPrompt::at));
}

std::vector<ScheduledPrompt> PromptSchedule::take_due(ScheduleClock::time_point now) {
  std::vector<ScheduledPrompt> due;
  for (auto it = prompts_.begin(); it != prompts_.end();) {
    if (it->second.at <= now) {
      due.push_back(std::move(it->second));
      it = prompts_.erase(it);
    } else {
      ++it;
    }
  }
  std::ranges::sort(due, {}, &ScheduledPrompt::at);
  return due;
}

}  // namespace mitten
