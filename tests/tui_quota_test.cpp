#include "tui_quota.hpp"

#include <gtest/gtest.h>

#include "session_time.hpp"

namespace mitten::tui {
namespace {

constexpr auto RESET = "2026-10-06T18:00:00Z";

std::time_t before_reset(std::time_t seconds) { return activity_time(std::string(RESET))->first - seconds; }

std::vector<std::string> texts(const std::vector<Row>& rows) {
  std::vector<std::string> result;
  for (const auto& row : rows) result.push_back(row.text.substr(0, row.text.find_last_not_of(' ') + 1));
  return result;
}

TEST(TuiQuota, SummarizesOnlyTheValuesTheAgentReported) {
  const auto now = before_reset(2 * 3600 + 5 * 60);
  EXPECT_EQ(
      quota_meter_text(
          {.meter_id = "five_hour", .used_percent = 42, .window = "PT5H", .resets_at = RESET, .status = "warning"},
          now),
      "42% used · 5-hour window · resets in 2h 5m · near limit");
  EXPECT_EQ(quota_meter_text({.meter_id = "cap", .used_percent = 24.8, .used = 12.4, .limit = 50, .unit = "USD"}, now),
            "24.8% used · 12.40 of 50.00 USD");
  EXPECT_EQ(quota_meter_text({.meter_id = "balance", .remaining = 118.5, .unit = "credits", .window = "P1M"}, now),
            "118.5 credits left · 1-month window");
  EXPECT_EQ(quota_meter_text({.meter_id = "overage", .used = 3, .window = "P1Y2M", .status = "_vendor"}, now),
            "3 used · window P1Y2M");
  EXPECT_EQ(quota_meter_text({.meter_id = "weekly", .resets_at = RESET, .status = "exceeded"}, before_reset(-60)),
            "reset time passed · limit reached");
  EXPECT_EQ(quota_meter_text({.meter_id = "weekly", .resets_at = RESET}, before_reset(3 * 86400 + 3600)),
            "resets in 3d 1h");
  EXPECT_EQ(quota_meter_text({.meter_id = "empty"}, now), "No values reported");
}

TEST(TuiQuota, ListsPoolsInAgentOrderAndTreatsUnknownStatesAsUnavailable) {
  const auto now = before_reset(3600);
  const acp::QuotaStatus quota{
      .pools = std::vector<acp::QuotaPool>{{.pool_id = "plan",
                                            .label = "Plan usage",
                                            .state = "exhausted",
                                            .meters = {{.meter_id = "five_hour",
                                                        .label = "5-hour limit",
                                                        .used_percent = 100,
                                                        .status = "exceeded"}}},
                                           {.pool_id = "extra_usage",
                                            .description = "Disabled by your organization",
                                            .url = "https://example.com/usage",
                                            .state = "_paused",
                                            .meters = {}}},
      .received_at = now - 300,
  };
  std::vector<Row> rows;
  append_quota_rows(rows, quota, 76, now);
  EXPECT_EQ(texts(rows), (std::vector<std::string>{
                             "Plan usage · Exhausted",
                             "  5-hour limit          100% used · limit reached",
                             "",
                             "extra_usage · Unavailable",
                             "  Disabled by your organization",
                             "  Manage                https://example.com/usage",
                             "",
                             "Updated 5m ago",
                         }));
  EXPECT_EQ(rows[1].role, StyleRole::Error);
  ASSERT_EQ(rows[0].spans.size(), 1u);
  EXPECT_EQ(rows[0].spans[0].role, StyleRole::Warning);
}

TEST(TuiQuota, ReportsMissingFailedAndEmptySnapshots) {
  std::vector<Row> rows;
  append_quota_rows(rows, std::nullopt, 76, 0);
  EXPECT_EQ(texts(rows), std::vector<std::string>{"The agent does not report account quota."});

  rows.clear();
  append_quota_rows(rows, acp::QuotaStatus{.requesting = true}, 76, 0);
  EXPECT_EQ(texts(rows), std::vector<std::string>{"Reading account quota…"});

  rows.clear();
  append_quota_rows(rows, acp::QuotaStatus{.pools = std::vector<acp::QuotaPool>{}, .received_at = 0, .error = "Busy"},
                    76, 30);
  EXPECT_EQ(texts(rows),
            (std::vector<std::string>{"Could not read quota: Busy", "The agent reports no quota for this account.", "",
                                      "Updated just now"}));
}

}  // namespace
}  // namespace mitten::tui
