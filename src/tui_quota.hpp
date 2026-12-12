#pragma once

#include <ctime>
#include <optional>
#include <string>
#include <vector>

#include "acp_types.hpp"
#include "tui_view.hpp"

namespace mitten::tui {

// Summarizes one meter from the values the agent reported, such as "42% used · 5-hour window · resets in 2h 5m".
std::string quota_meter_text(const acp::QuotaMeter& meter, std::time_t now);

// Rows of the account quota view. `quota` is absent when the agent did not advertise quota.
void append_quota_rows(std::vector<Row>& rows, const std::optional<acp::QuotaStatus>& quota, int width,
                       std::time_t now);

}  // namespace mitten::tui
