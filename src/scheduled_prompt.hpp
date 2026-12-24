#pragma once

#include <chrono>
#include <expected>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "session_types.hpp"

namespace mitten {

// Scheduled prompts are due at a local wall-clock time, so they use the system clock rather than a steady clock.
using ScheduleClock = std::chrono::system_clock;

// Resolves `HH:MM` to its next occurrence after `now`, or `YYYY-MM-DD HH:MM` to that date, in the process's local time
// zone. Either form may add `:SS`. The result is the earliest matching instant later than `now`, so a time repeated when
// the clocks go back resolves to its first occurrence that is still ahead. Local times skipped by a daylight saving
// change are rejected.
std::expected<ScheduleClock::time_point, std::string> parse_schedule_time(std::string_view text,
                                                                          ScheduleClock::time_point now);
// The local `YYYY-MM-DD HH:MM[:SS]` form that parse_schedule_time() accepts.
std::string schedule_time_value(ScheduleClock::time_point at);
// The local date and time with its weekday and zone abbreviation, such as `Sun 2026-12-13 00:30 JST`.
std::string schedule_time_label(ScheduleClock::time_point at);

struct ScheduledPrompt {
  SessionHandle handle;
  // The conversation the prompt was written for. A buffer that now shows another conversation must not receive it.
  std::string session_id;
  std::string text;
  ScheduleClock::time_point at;
};

// In-memory one-shot prompts, at most one per buffer. Taking a due entry removes it before the caller submits it, so
// an entry cannot fire twice, and cancelling it afterwards has nothing to remove.
class PromptSchedule {
public:
  // Adds or replaces the buffer's entry.
  void set(ScheduledPrompt prompt);
  const ScheduledPrompt* find(SessionHandle handle) const;
  std::optional<ScheduledPrompt> cancel(SessionHandle handle);
  // Cancels every entry that `cancelled` selects.
  void cancel_if(const std::function<bool(const ScheduledPrompt&)>& cancelled);
  // The earliest due time, if any entry is pending.
  std::optional<ScheduleClock::time_point> next() const;
  // Removes and returns every entry due at `now`, earliest first.
  std::vector<ScheduledPrompt> take_due(ScheduleClock::time_point now);
  bool empty() const { return prompts_.empty(); }

private:
  std::map<SessionHandle, ScheduledPrompt> prompts_;
};

}  // namespace mitten
