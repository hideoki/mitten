#include "scheduled_prompt.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <ctime>
#include <optional>
#include <string>

namespace mitten {
namespace {

// POSIX TZ rules need no time zone database, so these zones behave the same on every test host.
class ScheduledPromptTime : public testing::Test {
protected:
  void TearDown() override {
    if (previous_) {
      setenv("TZ", previous_->c_str(), 1);
    } else {
      unsetenv("TZ");
    }
    tzset();
  }

  void use_zone(const char* zone) {
    if (!saved_) {
      saved_ = true;
      if (const auto* current = std::getenv("TZ")) previous_ = current;
    }
    setenv("TZ", zone, 1);
    tzset();
  }

  static ScheduleClock::time_point local(int year, int month, int day, int hour, int minute) {
    std::tm fields{};
    fields.tm_year = year - 1900;
    fields.tm_mon = month - 1;
    fields.tm_mday = day;
    fields.tm_hour = hour;
    fields.tm_min = minute;
    fields.tm_isdst = -1;
    return ScheduleClock::from_time_t(std::mktime(&fields));
  }

private:
  bool saved_ = false;
  std::optional<std::string> previous_;
};

TEST_F(ScheduledPromptTime, TimeOfDayResolvesToItsNextOccurrence) {
  use_zone("JST-9");
  const auto now = local(2026, 12, 12, 20, 15) + std::chrono::seconds(30);
  EXPECT_EQ(parse_schedule_time("21:00", now), local(2026, 12, 12, 21, 0));
  // A time that has passed today, including the current minute, crosses midnight to the next day.
  EXPECT_EQ(parse_schedule_time(" 0:30 ", now), local(2026, 12, 13, 0, 30));
  EXPECT_EQ(parse_schedule_time("20:15", now), local(2026, 12, 13, 20, 15));
  // The next day can be in a new month and year.
  EXPECT_EQ(parse_schedule_time("00:30", local(2026, 12, 31, 23, 0)), local(2027, 1, 1, 0, 30));
  EXPECT_EQ(schedule_time_value(*parse_schedule_time("0:30", now)), "2026-12-13 00:30");
  EXPECT_EQ(schedule_time_label(*parse_schedule_time("0:30", now)), "Sun 2026-12-13 00:30 JST");
  // Seconds are optional and shown only when given.
  EXPECT_EQ(parse_schedule_time("20:15:45", now), local(2026, 12, 12, 20, 15) + std::chrono::seconds(45));
  EXPECT_EQ(parse_schedule_time("20:15:30", now), local(2026, 12, 13, 20, 15) + std::chrono::seconds(30));
  EXPECT_EQ(schedule_time_value(*parse_schedule_time("20:15:45", now)), "2026-12-12 20:15:45");
  // Explicit zero seconds read as the minute form.
  EXPECT_EQ(schedule_time_value(*parse_schedule_time("21:00:00", now)), "2026-12-12 21:00");
  EXPECT_EQ(schedule_time_label(*parse_schedule_time("21:00:00", now)), "Sat 2026-12-12 21:00 JST");
}

TEST_F(ScheduledPromptTime, ExplicitDateMustBeValidAndInTheFuture) {
  use_zone("UTC0");
  const auto now = local(2026, 12, 12, 20, 15);
  EXPECT_EQ(parse_schedule_time("2026-12-14 07:05", now), local(2026, 12, 14, 7, 5));
  EXPECT_EQ(parse_schedule_time("2026-12-12 20:15", now).error(), "Choose a time in the future");
  EXPECT_EQ(parse_schedule_time("2026-12-11 23:00", now).error(), "Choose a time in the future");
  EXPECT_EQ(parse_schedule_time("2027-02-30 10:00", now).error(), "Enter a valid date");
  EXPECT_EQ(parse_schedule_time("2026-12-13 24:00", now).error(),
            "Enter an hour from 00 to 23 and minutes and seconds from 00 to 59");
  EXPECT_EQ(parse_schedule_time("2026-12-13 10:00:60", now).error(),
            "Enter an hour from 00 to 23 and minutes and seconds from 00 to 59");
  for (const auto* text :
       {"", "tomorrow", "1230", "12:3", "12:300", "12:30:5", "2026/12/13 10:00", "2026-12-13", "10:00 pm"}) {
    EXPECT_EQ(parse_schedule_time(text, now).error(), "Enter HH:MM or YYYY-MM-DD HH:MM, optionally with :SS") << text;
  }
}

TEST_F(ScheduledPromptTime, SkippedLocalTimesAreRejected) {
  // US Eastern time skips 02:00-02:59 on 2027-03-14.
  use_zone("EST5EDT,M3.2.0,M11.1.0");
  EXPECT_EQ(parse_schedule_time("2027-03-14 02:30", local(2027, 3, 13, 12, 0)).error(),
            "That time does not exist in the local time zone");
  // A time of day skipped on the next day resolves to the following day.
  EXPECT_EQ(parse_schedule_time("02:30", local(2027, 3, 13, 12, 0)), local(2027, 3, 15, 2, 30));
}

TEST_F(ScheduledPromptTime, RepeatedLocalTimesResolveToTheEarliestFutureOccurrence) {
  // US Eastern time repeats 01:00-01:59 on 2027-11-07: first in EDT (UTC-4), then in EST (UTC-5).
  use_zone("EST5EDT,M3.2.0,M11.1.0");
  using namespace std::chrono;
  constexpr auto day = sys_days{year{2027} / November / 7};
  const ScheduleClock::time_point first = day + 5h + 30min;
  const ScheduleClock::time_point second = day + 6h + 30min;
  const ScheduleClock::time_point midnight = day + 4h + 30min;  // 00:30 EDT
  EXPECT_EQ(parse_schedule_time("01:30", midnight), first);
  EXPECT_EQ(parse_schedule_time("2027-11-07 01:30", midnight), first);
  EXPECT_EQ(schedule_time_label(first), "Sun 2027-11-07 01:30 EDT");
  // Once the first occurrence has passed, the second one is the next.
  const ScheduleClock::time_point between = day + 5h + 45min;  // 01:45 EDT
  EXPECT_EQ(parse_schedule_time("01:30", between), second);
  EXPECT_EQ(parse_schedule_time("2027-11-07 01:30", between), second);
  EXPECT_EQ(schedule_time_label(second), "Sun 2027-11-07 01:30 EST");
  EXPECT_EQ(parse_schedule_time("2027-11-07 01:30", second).error(), "Choose a time in the future");
}

ScheduledPrompt prompt(SessionHandle handle, std::string text, ScheduleClock::time_point at) {
  return {.handle = handle, .session_id = "session-" + std::to_string(handle), .text = std::move(text), .at = at};
}

TEST(PromptSchedule, KeepsOneEditablePromptPerBuffer) {
  const ScheduleClock::time_point base{std::chrono::hours(1000)};
  PromptSchedule schedule;
  EXPECT_FALSE(schedule.next());
  schedule.set(prompt(1, "first", base + std::chrono::minutes(10)));
  schedule.set(prompt(2, "other", base + std::chrono::minutes(20)));
  // Editing replaces the buffer's entry and its due time.
  schedule.set(prompt(1, "edited\nsecond line", base + std::chrono::minutes(30)));
  ASSERT_NE(schedule.find(1), nullptr);
  EXPECT_EQ(schedule.find(1)->text, "edited\nsecond line");
  EXPECT_EQ(schedule.next(), base + std::chrono::minutes(20));

  const auto cancelled = schedule.cancel(2);
  ASSERT_TRUE(cancelled);
  EXPECT_EQ(cancelled->text, "other");
  EXPECT_FALSE(schedule.cancel(2));
  EXPECT_EQ(schedule.find(2), nullptr);
  EXPECT_EQ(schedule.next(), base + std::chrono::minutes(30));

  schedule.set(prompt(4, "closed", base + std::chrono::minutes(5)));
  schedule.cancel_if([](const ScheduledPrompt& entry) { return entry.handle == 4; });
  EXPECT_EQ(schedule.find(4), nullptr);
  EXPECT_NE(schedule.find(1), nullptr);
  EXPECT_EQ(schedule.next(), base + std::chrono::minutes(30));
}

TEST(PromptSchedule, TakesDuePromptsOnce) {
  const ScheduleClock::time_point base{std::chrono::hours(1000)};
  PromptSchedule schedule;
  schedule.set(prompt(3, "late", base + std::chrono::minutes(2)));
  schedule.set(prompt(1, "later", base + std::chrono::minutes(5)));
  schedule.set(prompt(2, "early", base + std::chrono::minutes(1)));

  EXPECT_TRUE(schedule.take_due(base).empty());
  const auto due = schedule.take_due(base + std::chrono::minutes(2));
  ASSERT_EQ(due.size(), 2U);
  EXPECT_EQ(due[0].text, "early");
  EXPECT_EQ(due[1].text, "late");
  EXPECT_EQ(due[1].session_id, "session-3");
  // Taken entries are gone, so a repeated check or a later cancellation cannot act on them again.
  EXPECT_TRUE(schedule.take_due(base + std::chrono::minutes(2)).empty());
  EXPECT_FALSE(schedule.cancel(2));
  EXPECT_EQ(schedule.next(), base + std::chrono::minutes(5));
  EXPECT_EQ(schedule.take_due(base + std::chrono::hours(1)).size(), 1U);
  EXPECT_TRUE(schedule.empty());
}

}  // namespace
}  // namespace mitten
