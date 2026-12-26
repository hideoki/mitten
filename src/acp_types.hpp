#pragma once

#include <algorithm>
#include <compare>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "agent_config.hpp"
#include "elicitation.hpp"
#include "rpc_types.hpp"

namespace mitten::acp {

struct Content {
  std::string type;
  std::optional<std::string> text;
  std::optional<std::string> uri;
  std::optional<std::string> name{};
  std::optional<std::string> mime_type{};
  std::optional<std::string> data{};
};

struct FileChange {
  std::string operation;
  std::string path;
  std::optional<std::string> old_path;
  std::optional<std::string> file_type;
};

struct ToolPatch {
  std::string format;
  std::string text;
};

struct ToolContent {
  std::string type;
  std::optional<Content> content;
  std::optional<std::string> path;
  std::optional<std::string> old_text;
  std::optional<std::string> new_text;
  std::optional<std::vector<FileChange>> changes{};
  std::optional<ToolPatch> patch{};
  std::optional<std::string> terminal_id{};

  std::optional<std::string_view> terminal_reference() const {
    if (type == "terminal" && terminal_id && !terminal_id->empty()) return *terminal_id;
    return std::nullopt;
  }
};

struct Location {
  std::string path;
  std::optional<int> line;
};

enum class ActivityKind { Tool, Terminal, Subagent, Unknown };

struct ActivityId {
  ActivityKind kind;
  std::string id;

  auto operator<=>(const ActivityId&) const = default;
};

struct ToolCall {
  std::string tool_call_id;
  std::optional<std::string> title;
  std::optional<std::string> kind;
  std::optional<std::string> status;
  std::optional<std::vector<Location>> locations;
  std::optional<std::vector<ToolContent>> content;
  std::optional<rpc::Raw> raw_input;
  std::optional<rpc::Raw> raw_output;
  bool join_content_text = false;
  ActivityKind source = ActivityKind::Tool;
  std::optional<std::string> terminal_output{};

  ActivityId activity_id() const { return {source, tool_call_id}; }
};

struct ToolContentChunk {
  std::string tool_call_id;
  ToolContent content;
};

struct TerminalOutputChunk {
  std::string terminal_id;
  std::string text;
};

struct CommandInput {
  std::string hint;
};

struct Command {
  std::string name;
  std::string description;
  std::optional<CommandInput> input;
};

struct AuthMethod {
  std::string id;
  std::string name;
  std::optional<std::string> type;
  std::optional<std::string> description;
  std::optional<std::vector<std::string>> args;
  std::optional<NamedValues> env;
};

struct PermissionOption {
  std::string option_id;
  std::string name;
  std::string kind;
};

struct PermissionCommand {
  std::string command;
  std::string cwd;
  std::optional<std::string> tool_call_id;
  std::optional<std::string> terminal_id;
};

struct PermissionRequest {
  std::string title;
  std::optional<std::string> description;
  std::variant<std::monostate, ToolCall, PermissionCommand> subject;
  std::vector<PermissionOption> options;
  std::optional<rpc::Raw> raw_subject{};
  std::optional<rpc::Raw> raw_tool{};

  const ToolCall* tool() const { return std::get_if<ToolCall>(&subject); }
};

struct InteractionId {
  enum class Kind { Permission, Form, Url };
  Kind kind;
  std::uint64_t sequence;
  auto operator<=>(const InteractionId&) const = default;
};

struct InteractionStarted {
  InteractionId id;
  std::variant<PermissionRequest, std::string> context;
  std::vector<std::string> field_labels{};
};

struct InteractionFieldAnswer {
  std::size_t field;
  std::optional<FormValue> value;
};

struct InteractionResolved {
  enum class Outcome { Answered, Declined, Cancelled, Withdrawn, Interrupted, Selected, OpenApproved };
  InteractionId id;
  Outcome outcome;
  std::optional<PermissionOption> option{};
  std::vector<InteractionFieldAnswer> fields{};
};

struct Message {
  enum class Role { User, Agent, Thought, System };
  Role role;
  std::string text;
  bool append = false;
  std::optional<std::string> id{};
  bool upsert = false;
};

struct Notice {
  std::string severity;
  std::string title;
  std::optional<std::string> description;
};

struct Compaction {
  std::string compaction_id;
  // A chunk has no status and appends to the summary.
  std::string status;
  std::optional<std::vector<std::string>> summary;
  std::optional<std::string> error;

  void apply(Compaction update);
};

using Event = std::variant<Message, ToolCall, ToolContentChunk, TerminalOutputChunk, Notice, Compaction,
                           InteractionStarted, InteractionResolved>;

struct SessionInfo {
  std::string session_id;
  std::string cwd;
  std::optional<std::string> title;
  std::optional<std::string> updated_at;
  std::optional<std::vector<std::string>> additional_directories{};
};

struct SessionMetadata {
  // An empty string clears a listed value. An absent value leaves it intact.
  std::optional<std::string> title;
  std::optional<std::string> updated_at;
};

struct TitleTarget {
  std::string session_id;
  // Empty when the saved session has no known directory.
  std::string cwd;
};

// The outcome of a session/set_title request. A success carries the title the agent persisted.
struct TitleChange {
  TitleTarget target;
  std::expected<std::string, std::string> title;
};

struct SessionPage {
  std::vector<SessionInfo> sessions;
  std::optional<std::string> next_cursor;
};

struct CatalogReply {
  rpc::Id query;
  std::expected<SessionPage, std::string> result;
};

using ConfigValue = AgentSettingValue;

struct ConfigChoice {
  ConfigValue value;
  std::string name;
  std::optional<std::string> description;
};

struct ConfigOption {
  std::string id;
  std::string name;
  std::optional<std::string> description;
  std::optional<std::string> category;
  ConfigValue current;
  std::vector<ConfigChoice> choices;
};

// Finds the first option in an ACP category. The category is optional on the wire, so an uncategorized option whose ID
// is `model` or `mode` also matches when no option declares that category.
inline const ConfigOption* find_config_option(std::span<const ConfigOption> options, std::string_view category) {
  auto found = std::ranges::find_if(options, [&](const auto& option) { return option.category == category; });
  if (found == options.end() && (category == "model" || category == "mode")) {
    found =
        std::ranges::find_if(options, [&](const auto& option) { return !option.category && option.id == category; });
  }
  return found == options.end() ? nullptr : &*found;
}

struct PlanEntry {
  std::string content;
  std::string status;
};

struct PlanMarkdown {
  std::string content;
  std::optional<std::string> path;
};

struct Plan {
  std::string id;
  std::variant<std::vector<PlanEntry>, PlanMarkdown> content;
};

// ACP v2 reports each value as an independent patch, so either can be unknown.
struct ContextUsage {
  std::optional<std::uint64_t> used;
  std::optional<std::uint64_t> size;

  // Percentages need both values and a nonzero size.
  std::optional<double> percent() const {
    if (!used || !size || *size == 0) return std::nullopt;
    return 100.0 * static_cast<double>(*used) / static_cast<double>(*size);
  }
};

struct SessionCost {
  double amount;
  std::string currency;
};

// Account quota is connection state, not session usage. Every optional value is absent when the agent did not
// report it, and none of them means zero or unlimited.
struct QuotaMeter {
  std::string meter_id;
  std::optional<std::string> label;
  std::optional<double> used_percent;
  std::optional<double> used;
  std::optional<double> limit;
  std::optional<double> remaining;
  std::optional<std::string> unit;
  std::optional<std::string> window;
  std::optional<std::string> resets_at;
  std::optional<std::string> status;
};

struct QuotaPool {
  std::string pool_id;
  std::optional<std::string> label;
  std::optional<std::string> description;
  std::optional<std::string> url;
  std::optional<std::string> state;
  std::vector<QuotaMeter> meters;
};

struct QuotaStatus {
  // The latest snapshot in receipt order. Absent until the first response or notification.
  std::optional<std::vector<QuotaPool>> pools;
  std::optional<std::int64_t> received_at;  // Unix seconds of the latest snapshot.
  // The latest failed read. A later snapshot clears it, and the previous snapshot stays visible.
  std::optional<std::string> error;
  bool requesting = false;
};

struct UnansweredPrompt {
  std::uint64_t number;
  std::string session_id;
  std::string cwd;
  std::string agent_name;
  std::string key;
  std::string text;
  std::vector<Content> content;
  int protocol_version = 2;
};

}  // namespace mitten::acp
