#include "tui_tool_details.hpp"

#include <algorithm>
#include <charconv>
#include <format>
#include <ftxui/screen/string.hpp>
#include <ftxui/screen/string_internal.hpp>
#include <iterator>
#include <limits>
#include <map>
#include <ranges>
#include <utility>

#include "json_rpc.hpp"
#include "line_diff.hpp"
#include "tui_glyphs.hpp"

namespace mitten::tui::tool_detail {

struct Input {
  std::optional<std::string> command;
  std::optional<std::string> cmd;
};

struct Output {
  std::optional<int> exit_code;
  std::optional<int> snake_case_exit_code;
};

}  // namespace mitten::tui::tool_detail

template <>
struct glz::meta<mitten::tui::tool_detail::Output> {
  using T = mitten::tui::tool_detail::Output;
  static constexpr auto value = object("exitCode", &T::exit_code, "exit_code", &T::snake_case_exit_code);
};

namespace mitten::tui {

using acp_v1::ActivityKind;
using acp_v1::ToolCall;
using ftxui::string_width;

namespace {

struct ChangeCount {
  std::size_t added = 0;
  std::size_t removed = 0;
};

enum class ToolDetailMode { Activity, Permission };

HeadingStatus section_status(std::string_view status) {
  if (status == "pending") return {std::format("{} pending", glyph::ACTIVITY_PENDING), StyleRole::Secondary};
  if (status == "in_progress" || status == "running")
    return {std::format("{} running", glyph::ACTIVITY_RUNNING), StyleRole::ActivityRunning};
  if (status == "completed")
    return {std::format("{} completed", glyph::ACTIVITY_SUCCEEDED), StyleRole::ActivitySucceeded,
            ToolOutcome::Succeeded};
  if (status == "failed")
    return {std::format("{} failed", glyph::ACTIVITY_FAILED), StyleRole::Error, ToolOutcome::Failed};
  if (status == "cancelled")
    return {std::format("{} cancelled", glyph::ACTIVITY_CANCELLED), StyleRole::Secondary, ToolOutcome::Cancelled};
  return {display_text(status, false), StyleRole::Secondary};
}

HeadingStatus exit_status(int code, bool failed = false) {
  if (failed && code == 0)
    return {std::format("{} failed (exit 0)", glyph::ACTIVITY_FAILED), StyleRole::Error, ToolOutcome::Failed};
  const bool success = code == 0;
  return {std::format("{} exit {}", success ? glyph::ACTIVITY_SUCCEEDED : glyph::ACTIVITY_FAILED, code),
          success ? StyleRole::ActivitySucceeded : StyleRole::Error,
          success ? ToolOutcome::Succeeded : ToolOutcome::Failed};
}

struct ToolHeading {
  std::string_view verb;
  std::string title;
};

std::optional<std::string> tool_command(const ToolCall& tool) {
  if (tool.raw_input) {
    if (auto input = rpc::read<tool_detail::Input>(tool.raw_input->str)) {
      if (input->command && !input->command->empty()) return std::move(input->command);
      if (input->cmd && !input->cmd->empty()) return std::move(input->cmd);
    }
  }
  return std::nullopt;
}

ToolHeading tool_heading(const ToolCall& tool, bool paired) {
  const std::string_view title = tool.title ? *tool.title : std::string_view{};
  const auto verb = tool_verb(tool, paired);
  if (tool.source == ActivityKind::Tool && tool.kind == "execute") {
    if (auto command = tool_command(tool)) return {verb, std::move(*command)};
  }
  if (title.empty()) {
    return {verb,
            verb.empty() ? std::string(activity_label(tool.source)) + " " + tool.tool_call_id : tool.tool_call_id};
  }
  if (tool.source != ActivityKind::Tool) return {verb, std::string(title)};
  constexpr std::string_view READ_FILE_PREFIX = "Read file ";
  if (verb == "Read" && title.starts_with(READ_FILE_PREFIX)) {
    return {verb, std::string(title.substr(READ_FILE_PREFIX.size()))};
  }
  if (title == verb) return {verb, {}};
  if (!verb.empty() && title.starts_with(verb) && title[verb.size()] == ' ') {
    return {verb, std::string(title.substr(verb.size() + 1))};
  }
  return {verb, std::string(title)};
}

Row section_heading(std::string_view arrow, std::string_view title, HeadingStatus status, int width,
                    std::string_view verb = {}, std::optional<ChangeCount> changes = {}) {
  Row heading{.text = std::string(arrow), .role = status.role, .emphasized = true};
  const int available = width - string_width(arrow) - 1;
  if (available <= 0) return heading;
  heading.text += ' ';
  const auto append_status = [&](std::string_view label) {
    if (!verb.empty()) heading.spans.push_back({heading.text.size(), label.size(), StyleRole::ToolStatus});
    heading.text += label;
  };
  const int verb_width = string_width(verb);
  const int min_title_width = std::max(2, verb_width);
  if (available < min_title_width + 3) {
    append_status(fit_head(std::move(status.text), available));
    return heading;
  }
  const auto label = fit_head(std::move(status.text), available - min_title_width - 2);
  int title_width = available - 2 - string_width(label) - (verb.empty() ? 0 : verb_width + 1);
  std::string added;
  std::string removed;
  if (changes) {
    added = "+" + std::to_string(changes->added);
    removed = "-" + std::to_string(changes->removed);
    const int count_width = static_cast<int>(added.size() + removed.size()) + 3;
    if (title_width > count_width)
      title_width -= count_width - 1;
    else
      changes.reset();
  }
  if (!verb.empty()) {
    heading.spans.push_back({heading.text.size(), verb.size(), StyleRole::ToolAction});
    heading.text += verb;
    heading.emphasized = false;
  }
  if (title_width > 0 && !title.empty()) {
    if (!verb.empty()) heading.text += ' ';
    heading.text += fit_head(display_text(title, false), title_width);
  }
  if (changes) {
    heading.text += '(';
    heading.spans.push_back({heading.text.size(), added.size(), StyleRole::DiffAdded});
    heading.text += added + ' ';
    heading.spans.push_back({heading.text.size(), removed.size(), StyleRole::DiffRemoved});
    heading.text += removed + ") ";
  } else {
    heading.text += "  ";
  }
  append_status(label);
  return heading;
}

ChangeCount count_diff(const std::vector<DiffLine>& diff) {
  ChangeCount count;
  for (const auto& line : diff) {
    count.added += line.kind == DiffLine::Kind::Added;
    count.removed += line.kind == DiffLine::Kind::Removed;
  }
  return count;
}

std::string change_count(ChangeCount count) { return std::format("+{} -{}", count.added, count.removed); }

void wrap_diff_line(std::vector<Row>& rows, std::string_view line, std::string prefix, char marker, int width) {
  const auto role = marker == '+'   ? StyleRole::DiffAdded
                    : marker == '-' ? StyleRole::DiffRemoved
                                    : StyleRole::Secondary;
  if (string_width(prefix) + 4 > width) prefix.clear();
  prefix += marker;
  if (width > 1) prefix += ' ';
  if (width == 1) {
    wrap(rows, prefix, width, role);
    wrap(rows, line, width, role);
  } else {
    wrap(rows, line, width, role, prefix);
  }
}

void describe_diff(std::vector<Row>& rows, std::string_view path, std::string_view before, std::string_view after,
                   int width, ToolDetailMode mode) {
  const auto diff = line_diff(before, after);
  const auto mark_unterminated = [&](std::string_view text) {
    if (!text.empty() && !text.ends_with('\n')) {
      wrap(rows, "\\ No newline at end of file", width, StyleRole::Secondary);
    }
  };
  if (!diff) {
    if (!path.empty()) wrap(rows, path, width, StyleRole::Heading);
    wrap(rows, "Before", width, StyleRole::Warning, {}, true);
    if (mode == ToolDetailMode::Permission)
      wrap(rows, permission_value(before, true), width);
    else
      wrap(rows, before, width);
    mark_unterminated(before);
    wrap(rows, "After", width, StyleRole::Heading);
    if (mode == ToolDetailMode::Permission)
      wrap(rows, permission_value(after, true), width);
    else
      wrap(rows, after, width);
    mark_unterminated(after);
    return;
  }
  wrap(rows, (path.empty() ? std::string("Changes") : std::string(path)) + "  " + change_count(count_diff(*diff)),
       width, StyleRole::Heading);
  for (const auto& [kind, line] : *diff) {
    auto text = line;
    if (text.ends_with('\n')) text.remove_suffix(1);
    const char marker = kind == DiffLine::Kind::Added ? '+' : kind == DiffLine::Kind::Removed ? '-' : ' ';
    const auto escaped = mode == ToolDetailMode::Permission ? permission_label(text) : std::string{};
    wrap_diff_line(rows, escaped.empty() ? text : std::string_view(escaped), {}, marker, width);
    mark_unterminated(line);
  }
}

struct PatchRange {
  unsigned line;
  unsigned remaining;

  unsigned take() {
    --remaining;
    return line++;
  }
};

std::optional<PatchRange> patch_range(std::string_view text, char sign) {
  if (!text.starts_with(sign)) return {};
  const auto end = text.data() + text.size();
  unsigned line = 0;
  unsigned count = 1;
  auto [next, error] = std::from_chars(text.data() + 1, end, line);
  if (error != std::errc{}) return {};
  if (next != end && *next == ',') {
    const auto [count_end, count_error] = std::from_chars(next + 1, end, count);
    if (count_error != std::errc{}) return {};
    next = count_end;
  }
  if (next != end || (line == 0 && count != 0) || count > std::numeric_limits<unsigned>::max() - line) return {};
  return PatchRange{line, count};
}

template <typename Visitor>
std::optional<ChangeCount> visit_patch(std::string_view patch, Visitor visit) {
  std::optional<PatchRange> before, after;
  ChangeCount count;
  std::size_t number_width = 1;
  bool complete = true;
  bool has_hunk = false;
  const auto unfinished = [&] { return (before && before->remaining) || (after && after->remaining); };
  for (const auto part : patch | std::views::split('\n')) {
    const std::string_view line(part);
    if (line.starts_with("@@")) {
      complete = complete && !unfinished();
      before.reset();
      after.reset();
      if (line.starts_with("@@ -")) {
        const auto split = line.find(' ', 3);
        const auto end = line.find(" @@", split);
        if (split != line.npos && end != line.npos) {
          before = patch_range(line.substr(3, split - 3), '-');
          after = patch_range(line.substr(split + 1, end - split - 1), '+');
        }
      }
      has_hunk = true;
      complete = complete && before.has_value() && after.has_value();
      if (before && after) {
        number_width =
            std::to_string(std::max(before->line + before->remaining, after->line + after->remaining)).size();
      }
    } else if (before && after && !line.empty()) {
      const auto marker = line.front();
      const bool use_before = marker == ' ' || marker == '-';
      const bool use_after = marker == ' ' || marker == '+';
      if ((use_before || use_after) && (!use_before || before->remaining) && (!use_after || after->remaining)) {
        const auto old_number = use_before ? before->take() : 0;
        const auto new_number = use_after ? after->take() : 0;
        visit(line, old_number, new_number, number_width);
        count.added += marker == '+';
        count.removed += marker == '-';
        continue;
      }
      if (!line.starts_with("\\ No newline")) {
        complete = complete && !unfinished();
        before.reset();
        after.reset();
      }
    }
    visit(line, 0, 0, 0);
  }
  if (has_hunk && complete && !unfinished()) return count;
  return {};
}

void describe_patch(std::vector<Row>& rows, std::string_view patch, int width, ToolDetailMode mode) {
  const auto first_row = rows.size();
  const auto count =
      visit_patch(patch, [&](std::string_view line, unsigned before, unsigned after, std::size_t digits) {
        const auto escaped = mode == ToolDetailMode::Permission ? permission_label(line) : std::string{};
        const auto display = escaped.empty() ? line : std::string_view(escaped);
        if (before || after) {
          const auto old_number = before ? std::to_string(before) : "";
          const auto new_number = after ? std::to_string(after) : "";
          auto prefix = std::format("{:>{}} {:>{}} ", old_number, digits, new_number, digits);
          wrap_diff_line(rows, display.substr(1), std::move(prefix), line.front(), width);
        } else {
          wrap(rows, display, width, StyleRole::Secondary);
        }
      });
  if (count) {
    std::vector<Row> summary;
    wrap(summary, "Patch  " + change_count(*count), width, StyleRole::Heading);
    rows.insert(rows.begin() + first_row, std::make_move_iterator(summary.begin()),
                std::make_move_iterator(summary.end()));
  }
}

std::optional<ChangeCount> edit_change_count(const ToolCall& tool) {
  if (tool.kind != "edit" || tool.status != "completed" || !tool.content) return {};
  std::optional<ChangeCount> total;
  for (const auto& item : *tool.content) {
    if (item.type != "diff") continue;
    std::optional<ChangeCount> count;
    if (item.changes) {
      if (item.patch && item.patch->format == "git_patch") {
        count = visit_patch(item.patch->text, [](std::string_view, unsigned, unsigned, std::size_t) {});
      }
    } else if (item.new_text) {
      const std::string_view before = item.old_text ? *item.old_text : std::string_view{};
      if (const auto diff = line_diff(before, *item.new_text)) count = count_diff(*diff);
    }
    if (!count) return {};
    if (!total) total.emplace();
    total->added += count->added;
    total->removed += count->removed;
  }
  return total;
}

std::string detail_path(std::string_view path, ToolDetailMode mode) {
  return mode == ToolDetailMode::Permission ? permission_value(path) : std::string(path);
}

void describe_file_changes(std::vector<Row>& rows, const acp_v1::ToolContent& diff, int width, ToolDetailMode mode) {
  for (const auto& change : *diff.changes) {
    auto label = mode == ToolDetailMode::Permission ? permission_label(change.operation) : change.operation;
    if (change.file_type) {
      label +=
          " (" + (mode == ToolDetailMode::Permission ? permission_label(*change.file_type) : *change.file_type) + ")";
    }
    if (change.old_path) label += std::format("  {} {}", detail_path(*change.old_path, mode), glyph::RENAME_ARROW);
    wrap(rows, label + "  " + detail_path(change.path, mode), width, StyleRole::Warning);
  }
  if (diff.patch && diff.patch->format == "git_patch")
    describe_patch(rows, diff.patch->text, width, mode);
  else if (diff.patch && mode == ToolDetailMode::Permission) {
    wrap(rows, "Patch  " + permission_value(diff.patch->format), width, StyleRole::Heading);
    wrap(rows, permission_value(diff.patch->text, true), width);
  }
}

bool invisible_permission_character(std::uint32_t codepoint) {
  using ftxui::CodepointToWordBreakProperty;
  using ftxui::WordBreakProperty;
  return ftxui::IsControl(codepoint) || CodepointToWordBreakProperty(codepoint) == WordBreakProperty::Format ||
         codepoint == 0xa0 || codepoint == 0x34f || codepoint == 0x1680 ||
         (codepoint >= 0x2000 && codepoint <= 0x200f) || (codepoint >= 0x2028 && codepoint <= 0x202f) ||
         codepoint == 0x205f || (codepoint >= 0x2060 && codepoint <= 0x206f) || codepoint == 0x3000;
}

std::string escape_permission(std::string_view value, bool multiline, bool preserve_json = false) {
  std::string output;
  for (std::size_t position = 0; position < value.size();) {
    std::size_t end = position;
    std::uint32_t codepoint{};
    const bool decoded = ftxui::EatCodePoint(value, position, &end, &codepoint);
    const auto bytes = value.substr(position, end - position);
    if (!decoded || (bytes.size() > 1 && !glz::validate_utf8(bytes.data(), bytes.size()))) {
      output += std::format("\\x{{{:02x}}}", static_cast<unsigned char>(value[position++]));
      continue;
    }
    switch (codepoint) {
      case '\t':
        output += "\\t";
        break;
      case '\r':
        output += "\\r";
        break;
      case '\n':
        output += multiline ? "\\n\n" : "\\n";
        break;
      case '\\':
      case '"':
        if (!preserve_json) output += '\\';
        output += static_cast<char>(codepoint);
        break;
      default:
        if (invisible_permission_character(codepoint))
          output += std::format("\\u{{{:x}}}", codepoint);
        else
          output += bytes;
    }
    position = end;
  }
  return output;
}

}  // namespace

std::string permission_value(std::string_view value, bool multiline) {
  return '"' + escape_permission(value, multiline) + '"';
}

std::string permission_label(std::string_view value) { return escape_permission(value, false); }

std::string_view activity_label(ActivityKind kind) {
  switch (kind) {
    case ActivityKind::Tool:
      return "Tool";
    case ActivityKind::Terminal:
      return "Terminal";
    case ActivityKind::Subagent:
      return "Subagent";
    case ActivityKind::Unknown:
      return "Activity";
  }
  return "Activity";
}

std::string activity_status(const ToolCall& tool) {
  if (tool.status) return *tool.status;
  if (tool.source == ActivityKind::Tool) return "pending";
  return tool.source == ActivityKind::Terminal ? "running" : "unknown";
}

std::string_view tool_verb(const ToolCall& tool, bool paired) {
  const std::string_view title = tool.title ? *tool.title : std::string_view{};
  if (tool.source == ActivityKind::Terminal) return paired ? "Call" : "Run";
  if (tool.source != ActivityKind::Tool) return {};
  if (tool.kind == "execute") return paired ? "Call" : "Run";
  if (tool.kind == "read") return title == "List" || title.starts_with("List ") ? "List" : "Read";
  if (tool.kind == "write") return "Write";
  if (tool.kind == "edit") return "Edit";
  if (tool.kind == "delete") return "Delete";
  if (tool.kind == "move") return "Move";
  if (tool.kind == "search") return "Search";
  if (tool.kind == "fetch") return "Fetch";
  if (tool.kind == "think") return "Think";
  if (tool.kind == "switch_mode") return "Switch";
  return "Call";
}

HeadingStatus tool_heading_status(const ToolCall& tool) {
  const auto status = activity_status(tool);
  if (tool.source == ActivityKind::Terminal) {
    // The client represents terminal exit status as "exited (code) signal", with either field optional.
    const std::string_view value(status);
    if (const auto close = value.find(')', 8); value.starts_with("exited (") && close != value.npos) {
      const auto number = value.substr(8, close - 8);
      int code = 0;
      const auto [end, error] = std::from_chars(number.data(), number.data() + number.size(), code);
      if (error == std::errc{} && end == number.data() + number.size()) {
        const auto suffix = value.substr(close + 1);
        if (suffix.empty()) return exit_status(code);
        return {std::format("{} exit {}{}", glyph::ACTIVITY_FAILED, code, display_text(suffix, false)),
                StyleRole::Error, ToolOutcome::Failed};
      }
    } else if (value.starts_with("exited ") && !value.starts_with("exited (")) {
      return {std::format("{} {}", glyph::ACTIVITY_FAILED, display_text(value.substr(7), false)), StyleRole::Error,
              ToolOutcome::Failed};
    }
    if (value == "exited") return {"exited", StyleRole::Secondary, ToolOutcome::Finished};
  }
  if (tool.kind == "execute" && tool.raw_output && (status == "completed" || status == "failed")) {
    if (const auto result = rpc::read<tool_detail::Output>(tool.raw_output->str)) {
      const auto code = result->exit_code ? result->exit_code : result->snake_case_exit_code;
      if (code) return exit_status(*code, status == "failed");
    }
  }
  return section_status(status);
}

Row describe_section_heading(std::string_view arrow, std::string_view title, std::string_view status, int width) {
  return section_heading(arrow, title, section_status(status), width);
}

Row describe_tool_heading(const ToolCall& tool, std::string_view arrow, HeadingStatus status, int width, bool paired) {
  const auto label = tool_heading(tool, paired);
  const auto changes = edit_change_count(tool);
  const std::string_view title = changes && label.title.empty() ? "Edited" : std::string_view(label.title);
  return section_heading(arrow, title, std::move(status), width, label.verb, changes);
}

namespace {

void describe_tool_content(std::vector<Row>& rows, const ToolCall& tool, int width, ToolDetailMode mode) {
  if (tool.content) {
    for (auto next = tool.content->begin(); next != tool.content->end();) {
      const auto& item = *next++;
      if (item.path && !(item.type == "diff" && item.new_text && !item.changes)) {
        wrap(rows, detail_path(*item.path, mode), width);
      }
      if (item.type == "terminal" && item.terminal_id)
        wrap(rows, "Terminal  " + detail_path(*item.terminal_id, mode), width, StyleRole::Secondary);
      if (item.content && item.content->text) {
        auto text = *item.content->text;
        while (tool.join_content_text && next != tool.content->end() && next->type == "content" && next->content &&
               next->content->type == "text" && next->content->text) {
          text += *next++->content->text;
        }
        wrap(rows, mode == ToolDetailMode::Permission ? permission_value(text, true) : text, width);
      }
      if (item.type == "diff" && item.changes) {
        describe_file_changes(rows, item, width, mode);
      } else if (item.type == "diff" && item.new_text) {
        const std::string_view before = item.old_text ? *item.old_text : std::string_view{};
        const auto path = item.path ? detail_path(*item.path, mode) : std::string{};
        describe_diff(rows, path, before, *item.new_text, width, mode);
      }
    }
  }
}

using PermissionFields = std::map<std::string, rpc::Raw, std::less<>>;

std::optional<PermissionFields> read_permission_fields(std::string_view raw) {
  auto fields = rpc::read<PermissionFields>(raw);
  if (!fields) return std::nullopt;
  // Check for duplicate top-level names before presenting a map of the fields.
  bool quoted = false;
  bool escaped = false;
  int depth = 0;
  std::size_t count = 0;
  for (const char ch : raw) {
    if (quoted) {
      if (escaped)
        escaped = false;
      else if (ch == '\\')
        escaped = true;
      else if (ch == '"')
        quoted = false;
    } else if (ch == '"') {
      quoted = true;
    } else if (ch == '{' || ch == '[') {
      ++depth;
    } else if (ch == '}' || ch == ']') {
      --depth;
    } else if (ch == ':' && depth == 1) {
      ++count;
    }
  }
  if (count != fields->size()) return std::nullopt;
  return std::move(*fields);
}

void describe_permission_field(std::vector<Row>& rows, std::string_view name, const rpc::Raw& raw, int width) {
  const auto string = rpc::read<std::string>(raw.str);
  wrap(rows,
       std::string(name) + "  " + (string ? permission_value(*string, true) : escape_permission(raw.str, true, true)),
       width);
}

void describe_permission_input(std::vector<Row>& rows, const rpc::Raw& input, int width, bool raw_details) {
  if (auto fields = read_permission_fields(input.str)) {
    const bool has_command = fields->contains("command");
    for (const auto& [key, label] : {std::pair{"command", "Command"},
                                     {"cmd", has_command ? "Command (cmd)" : "Command"},
                                     {"cwd", "Directory"},
                                     {"workingDirectory", "Working directory"},
                                     {"toolName", "Tool"},
                                     {"serverName", "MCP server"},
                                     {"arguments", "Arguments"},
                                     {"args", "Arguments (args)"},
                                     {"argv", "Argument vector"},
                                     {"env", "Environment"}}) {
      if (const auto found = fields->find(key); found != fields->end()) {
        describe_permission_field(rows, label, found->second, width);
        fields->erase(found);
      }
    }
    for (const auto& [key, value] : *fields) describe_permission_field(rows, permission_value(key), value, width);
    if (!raw_details) return;
  }
  wrap(rows, "Raw input", width, StyleRole::Secondary, {}, true);
  wrap(rows, escape_permission(input.str, true, true), width);
}

void describe_tool_fields(std::vector<Row>& rows, const rpc::Raw& raw, int width) {
  if (const auto tool = read_permission_fields(raw.str)) {
    for (const auto& [name, value] : *tool) {
      constexpr std::string_view represented[] = {"toolCallId", "title",    "kind",      "locations",
                                                  "content",    "rawInput", "rawOutput", "status"};
      if (!std::ranges::contains(represented, name))
        describe_permission_field(rows, "Tool " + permission_value(name), value, width);
    }
  } else {
    describe_permission_field(rows, "Tool subject", raw, width);
  }
}

void describe_subject_fields(std::vector<Row>& rows, const rpc::Raw& subject, bool command, int width,
                             bool raw_details) {
  const auto fields = read_permission_fields(subject.str);
  if (fields) {
    for (const auto& [key, raw] : *fields) {
      if (key == "toolCall" && !command) {
        describe_tool_fields(rows, raw, width);
      } else if (key != "type" &&
                 !(command && (key == "command" || key == "cwd" || key == "toolCallId" || key == "terminalId"))) {
        describe_permission_field(rows, permission_value(key), raw, width);
      }
    }
    if (!raw_details) return;
  }
  wrap(rows, "Raw subject", width, StyleRole::Secondary, {}, true);
  wrap(rows, escape_permission(subject.str, true, true), width);
}

}  // namespace

void describe_permission(std::vector<Row>& rows, const acp_v1::PermissionRequest& request, int width,
                         bool raw_details) {
  wrap(rows, permission_label(request.title), width);
  if (request.description) wrap(rows, permission_value(*request.description, true), width);
  if (const auto* tool = request.tool()) {
    if (tool->title && *tool->title != request.title) wrap(rows, "Tool  " + permission_value(*tool->title), width);
    wrap(rows, "Tool call  " + permission_value(tool->tool_call_id), width, StyleRole::Secondary);
    if (tool->kind) wrap(rows, "Kind  " + permission_value(*tool->kind), width, StyleRole::Secondary);
    if (tool->raw_input) describe_permission_input(rows, *tool->raw_input, width, raw_details);
    if (tool->locations) {
      for (const auto& location : *tool->locations) {
        const auto suffix = location.line ? ":" + std::to_string(*location.line) : "";
        wrap(rows, "Path  " + permission_value(location.path) + suffix, width);
      }
    }
    describe_tool_content(rows, *tool, width, ToolDetailMode::Permission);
    if (raw_details && tool->raw_output) describe_permission_field(rows, "Output", *tool->raw_output, width);
  } else if (const auto* command = std::get_if<acp_v1::PermissionCommand>(&request.subject)) {
    wrap(rows, "Command  " + permission_value(command->command, true), width);
    wrap(rows, "Directory  " + permission_value(command->cwd), width);
    if (command->tool_call_id)
      wrap(rows, "Tool call  " + permission_value(*command->tool_call_id), width, StyleRole::Secondary);
    if (command->terminal_id)
      wrap(rows, "Terminal  " + permission_value(*command->terminal_id), width, StyleRole::Secondary);
  }
  if (request.raw_subject) describe_subject_fields(rows, *request.raw_subject, !request.tool(), width, raw_details);
  if (request.raw_tool) {
    describe_tool_fields(rows, *request.raw_tool, width);
    if (raw_details) {
      wrap(rows, "Raw tool call", width, StyleRole::Secondary, {}, true);
      wrap(rows, escape_permission(request.raw_tool->str, true, true), width);
    }
  }
}

void describe_tool(std::vector<Row>& rows, const ToolCall& tool, int width) {
  constexpr auto mode = ToolDetailMode::Activity;
  if (tool.kind) {
    wrap(rows, "Kind  " + *tool.kind, width, StyleRole::Secondary);
  }
  if (tool.locations) {
    for (const auto& location : *tool.locations) {
      const auto suffix = location.line ? ":" + std::to_string(*location.line) : "";
      wrap(rows, detail_path(location.path, mode) + suffix, width);
    }
  }
  if (tool.raw_input) {
    wrap(rows, tool.raw_input->str, width);
  }
  if (tool.raw_output) {
    wrap(rows, "Output", width, StyleRole::Secondary, {}, true);
    const auto text = rpc::read<std::string>(tool.raw_output->str);
    wrap(rows, text ? *text : tool.raw_output->str, width);
  }
  if (tool.terminal_output && !tool.terminal_output->empty()) wrap(rows, *tool.terminal_output, width);
  describe_tool_content(rows, tool, width, mode);
}

}  // namespace mitten::tui
