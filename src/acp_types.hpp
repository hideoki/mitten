#pragma once

#include <expected>
#include <vector>

#include "agent_config.hpp"
#include "json_rpc.hpp"

namespace mitten::acp_v1 {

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

  const ToolCall* tool() const { return std::get_if<ToolCall>(&subject); }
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

using Event = std::variant<Message, ToolCall, ToolContentChunk, TerminalOutputChunk, Notice, Compaction>;

struct SessionUpdate {
  std::string session_id;
  rpc::Raw update;
};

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

struct ContextUsage {
  std::uint64_t used;
  std::uint64_t size;
};

struct SessionCost {
  double amount;
  std::string currency;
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

}  // namespace mitten::acp_v1

template <>
struct glz::meta<mitten::acp_v1::Content> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::FileChange> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::ToolContent> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::ToolCall> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::PermissionOption> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::SessionUpdate> : glz::camel_case {};
