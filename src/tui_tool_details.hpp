#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "acp_types.hpp"
#include "tui_view.hpp"

namespace mitten::tui {

enum class ToolOutcome { Succeeded, Failed, Cancelled, Finished, Active };

struct HeadingStatus {
  std::string text;
  StyleRole role;
  ToolOutcome outcome = ToolOutcome::Active;
};

std::string_view activity_label(acp_v1::ActivityKind kind);
std::string activity_status(const acp_v1::ToolCall& tool);
std::string_view tool_verb(const acp_v1::ToolCall& tool, bool paired = false);
HeadingStatus tool_heading_status(const acp_v1::ToolCall& tool);
Row describe_section_heading(std::string_view arrow, std::string_view title, std::string_view status, int width);
Row describe_tool_heading(const acp_v1::ToolCall& tool, std::string_view arrow, HeadingStatus status, int width,
                          bool paired = false);
enum class ToolDetailMode { Activity, Permission };

std::string permission_value(std::string_view value, bool multiline = false);
void describe_permission_command(std::vector<Row>& rows, std::string_view command, int width);
void describe_tool(std::vector<Row>& rows, const acp_v1::ToolCall& tool, int width,
                   ToolDetailMode mode = ToolDetailMode::Activity);

}  // namespace mitten::tui
