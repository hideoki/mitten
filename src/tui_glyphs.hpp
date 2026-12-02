#pragma once

#include <array>
#include <string_view>

namespace mitten::tui::glyph {

inline constexpr std::string_view PROMPT_MARKER = "›";
inline constexpr std::string_view FORM_INPUT_MARKER = "›";
inline constexpr std::string_view FORM_FOCUS_MARKER = ">";
inline constexpr std::string_view USER_MESSAGE_MARKER = ">";
inline constexpr std::string_view AGENT_REPLY_MARKER = "*";
inline constexpr std::string_view SYSTEM_MESSAGE_MARKER = "!";
inline constexpr std::string_view THINKING_BULLET = "•";
inline constexpr std::string_view EXPANDED = "-";
inline constexpr std::string_view COLLAPSED = "+";
inline constexpr std::string_view ACTIVITY_HEADING = "·";

inline constexpr std::string_view ACTIVITY_PENDING = "·";
inline constexpr std::string_view ACTIVITY_RUNNING = "…";
inline constexpr std::string_view ACTIVITY_SUCCEEDED = "✓";
inline constexpr std::string_view ACTIVITY_FAILED = "✗";
inline constexpr std::string_view ACTIVITY_CANCELLED = "×";

inline constexpr std::string_view TRUNCATION = "…";
inline constexpr std::string_view PROMPT_PREVIEW_OMISSION = "…";
inline constexpr std::string_view TOOL_OUTPUT_OMISSION = "…";
inline constexpr std::string_view PENDING_KEY = "…";

inline constexpr std::string_view ECHO_SEPARATOR = "·";
// Background notice markers keep waiting requests and unseen completions distinguishable without color.
inline constexpr std::string_view SESSION_IDLE = "○";
inline constexpr std::string_view NOTICE_WAITING = "!";
inline constexpr std::string_view NOTICE_UNSEEN = "●";
inline constexpr std::string_view SETTINGS_SEPARATOR = ":";
inline constexpr std::string_view DETAIL_SEPARATOR = "·";
inline constexpr std::string_view ACTIVITY_SUMMARY_SEPARATOR = "-";
inline constexpr std::string_view MARKDOWN_TABLE_SEPARATOR = "│";
inline constexpr std::string_view MARKDOWN_STACKED_TABLE_SEPARATOR = "/";
inline constexpr std::string_view MARKDOWN_CODE_MARKER = "│";
inline constexpr std::string_view MARKDOWN_LIST_BULLET = "•";
inline constexpr std::string_view RENAME_ARROW = "→";

inline constexpr std::string_view UNANSWERED_FIELD = "—";
inline constexpr std::string_view RADIO_SELECTED = "(*)";
inline constexpr std::string_view RADIO_UNSELECTED = "( )";
inline constexpr std::string_view CHECKBOX_CHECKED = "[x]";
inline constexpr std::string_view CHECKBOX_UNCHECKED = "[ ]";

// The animation redraws existing cells in place. Each of these glyphs must occupy one terminal column.
inline constexpr std::string_view PROMPT_HEADER_SEPARATOR = "─";
inline constexpr std::string_view PROMPT_TRANSITION = "┄";
inline constexpr std::string_view PROMPT_WAITING = "━";
inline constexpr std::string_view PROMPT_ERROR = "═";
inline constexpr std::array<std::string_view, 10> SPINNER_BRAILLE{"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
inline constexpr std::array<std::string_view, 4> SPINNER_LINE{"|", "/", "-", "\\"};
inline constexpr std::array<std::string_view, 4> SPINNER_CIRCLE{"◐", "◓", "◑", "◒"};

}  // namespace mitten::tui::glyph
