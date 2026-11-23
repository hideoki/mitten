#pragma once

#include <deque>
#include <functional>
#include <map>
#include <set>
#include <span>
#include <vector>

#include "agent_config.hpp"
#include "elicitation.hpp"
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

struct PermissionRequest {
  std::string session_id;
  ToolCall tool_call;
  std::vector<PermissionOption> options;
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

struct UrlElicitation {
  std::string id;
  std::string message;
  std::string url;
  std::string host;
};

struct UnansweredPrompt {
  std::uint64_t number;
  std::string session_id;
  std::string cwd;
  std::string agent_name;
  std::string key;
  std::string text;
  std::vector<Content> content;
};

class Client {
public:
  enum class State {
    Starting,
    CreatingSession,
    LoadingSession,
    ListingSessions,
    ClosingSession,
    DeletingSession,
    Closed,
    SettingConfig,
    AuthenticationRequired,
    Authenticating,
    LoggingOut,
    Ready,
    Running,
    Cancelling,
    Failed
  };

  using Send = std::function<bool(std::string)>;

  Client(std::string cwd, Send send, std::string resume_id = {}, SessionOptions options = {}, bool prefer_v2 = false,
         std::vector<UnansweredPrompt> unanswered = {});
  void start(bool terminal_auth = false);
  bool needs_v1_fallback() const { return v1_fallback_requested_; }
  void start_v1_fallback();
  int protocol_version() const { return use_v2_ ? 2 : 1; }
  std::optional<std::string> reconnect_after_terminal_authentication();
  bool can_submit() const;
  bool can_cancel() const;
  bool submit(std::string prompt, std::span<const Content> attachments = {});
  const std::vector<UnansweredPrompt>& unanswered_prompts() const { return unanswered_prompts_; }
  std::vector<UnansweredPrompt> take_unanswered_prompts();
  bool retry_prompt(std::uint64_t number);
  std::size_t pending_prompt_count() const { return v2_prompts_.size(); }
  void cancel();
  const std::optional<std::vector<ActivityId>>& background() const { return background_; }
  bool can_cancel_activity(const ActivityId& activity) const;
  bool cancel_activity(const ActivityId& activity);
  void authenticate(std::string_view method);
  void logout();
  bool list_sessions(bool all, const std::optional<std::string>& cursor = {});
  bool list_recent_sessions();
  std::optional<std::vector<SessionInfo>> take_recent_sessions();
  bool new_session();
  bool close_session();
  bool delete_session(std::string_view session_id);
  std::optional<std::string> take_deleted_session();
  bool can_reopen_sessions() const { return can_load_sessions_ || can_resume_sessions_; }
  bool replays_session_history() const { return can_load_sessions_ || (use_v2_ && can_resume_sessions_); }
  bool can_delete_sessions() const { return can_delete_sessions_; }
  bool can_logout() const { return can_logout_; }
  bool can_authenticate() const;
  bool load_session(const SessionInfo& session);
  std::optional<SessionPage> take_session_page();
  bool set_config(std::string_view id, const ConfigValue& value);
  void choose_permission(std::size_t index);
  const ElicitationForm* form() const;
  const UrlElicitation* url_elicitation() const;
  std::optional<std::uint64_t> elicitation_sequence() const;
  std::expected<void, std::string> answer_form(FormAction action, FormValues values = {});
  std::expected<void, std::string> answer_url(FormAction action);
  void receive(std::string_view line);
  void disconnected(std::string reason);

  State state() const { return state_; }
  std::string_view status() const { return status_; }
  std::string_view agent() const { return agent_; }
  std::string_view cwd() const { return cwd_; }
  std::string_view session_id() const { return session_id_; }
  const SessionMetadata& session_metadata() const { return session_metadata_; }
  const std::vector<Command>& commands() const { return commands_; }
  const std::vector<AuthMethod>& auth_methods() const { return auth_methods_; }
  const std::vector<ConfigOption>& config_options() const { return config_options_; }
  const std::vector<Plan>& plans() const { return plans_; }
  const std::optional<ContextUsage>& context_usage() const { return context_usage_; }
  const std::optional<SessionCost>& session_cost() const { return session_cost_; }
  bool supports_images() const { return supports_images_; }
  const PermissionRequest* permission() const;
  std::optional<std::uint64_t> permission_sequence() const;
  std::vector<Event> take_events();

private:
  template <class T>
  bool send(const T& message) {
    auto encoded = glz::write_json(message);
    return encoded && send_(std::move(*encoded));
  }

  template <class Params>
  bool request(std::string_view method, const Params& params) {
    return request(method, params, pending_);
  }

  template <class Params>
  bool request(std::string_view method, const Params& params, std::optional<rpc::Id>& pending) {
    const rpc::Id id = ++next_id_;
    if (!send(rpc::Request<Params>{.id = id, .method = method, .params = params})) {
      return false;
    }
    pending = id;
    return true;
  }

  void open_session();
  std::string_view reopen_method() const;
  void session_ready(std::string session_id);
  void clear_session_data();
  void session_setup_failed(std::string error);
  void restore_idle_state();
  void report_authentication_required(std::string reason);
  void authentication_failed(std::string reason);
  void replace_config(const std::vector<rpc::Raw>& options);
  void start_initial_settings();
  void apply_initial_settings();
  void replace_v2_commands(const std::vector<rpc::Raw>& commands);
  void on_response(const rpc::Incoming& message);
  bool on_recent_sessions_response(const rpc::Incoming& message);
  void on_session_list_response(const rpc::Incoming& message);
  void on_session_end_response(const rpc::Incoming& message);
  void on_config_response(const rpc::Incoming& message);
  void start_v2();
  void open_v2_session();
  void receive_v2(std::string_view line);
  void on_v2_response(const rpc::Incoming& message);
  bool on_v2_prompt_response(const rpc::Incoming& message);
  void on_v2_session_setup(const rpc::Incoming& message);
  void on_v2_update(const SessionUpdate& update, bool replaying = false);
  void on_v2_tool_update(std::string_view kind, std::string_view payload);
  void on_v2_terminal_update(std::string_view kind, std::string_view payload);
  void on_v2_subagent_update(std::string_view payload, bool replaying);
  void on_v2_subagent_state(std::string_view session_id, std::string_view state);
  void on_v2_background(const rpc::Raw& background);
  bool on_v2_activity_response(const rpc::Incoming& message);
  bool submit_v2(std::vector<Content> content, std::string text);
  std::optional<rpc::Id> send_v2_prompt(const UnansweredPrompt& prompt);
  void track_v2_prompt(rpc::Id id, UnansweredPrompt prompt, bool retrying);
  void cancel_v2();
  void refresh_v2_turn_state();
  void on_prompt_response(std::string_view payload);
  void on_request(const rpc::Id& id, std::string_view method, std::string_view params);
  void on_elicitation_request(const rpc::Id& id, std::string_view params);
  void on_elicitation_complete(std::string_view params);
  void on_notification(std::string_view method, std::string_view params);
  void on_cancel_request(std::string_view params);
  void on_session_update(const SessionUpdate& update, bool replaying = false);
  void update_tool(const ToolCall& tool, bool initial = false);
  void cancel_permissions();
  bool cancel_elicitations(const std::optional<rpc::Id>& request_id, bool include_session);
  bool send_elicitation_answer(const rpc::Id& id, FormAction action, std::optional<FormValues> values = {});
  bool answer_permission(const rpc::Id& id, std::optional<std::string> option);
  void respond_error(const rpc::Id& id, int code, std::string message);
  void transport_error();
  void report(std::string text);

  struct PendingPermission {
    rpc::Id id;
    std::uint64_t sequence;
    PermissionRequest request;
  };

  struct PendingElicitation {
    rpc::Id id;
    std::uint64_t sequence;
    std::optional<rpc::Id> request_scope;
    std::variant<ElicitationForm, UrlElicitation> content;
  };

  struct EarlyUpdates {
    std::vector<SessionUpdate> updates;
    std::size_t bytes = 0;
    bool overflow = false;

    void add(SessionUpdate update);
  };

  Send send_;
  std::string cwd_;
  SessionOptions options_;
  std::optional<SessionInfo> load_target_;
  std::optional<SessionPage> session_page_;
  std::optional<std::vector<SessionInfo>> recent_sessions_;
  bool can_load_sessions_ = false;
  bool can_resume_sessions_ = false;
  bool can_list_sessions_ = false;
  bool session_closed_ = false;
  bool can_close_sessions_ = false;
  bool can_delete_sessions_ = false;
  bool can_logout_ = false;
  bool retry_session_setup_ = false;
  bool authentication_was_required_ = false;
  bool terminal_auth_ = false;
  bool use_v2_ = false;
  bool v1_fallback_requested_ = false;
  enum class Foreground { Idle, Running, RequiresAction, Unknown };
  Foreground foreground_ = Foreground::Idle;
  struct PendingPrompt {
    UnansweredPrompt submission;
    bool awaiting_activity;
    bool cancel_requested = false;
  };
  std::map<rpc::Id, PendingPrompt> v2_prompts_;
  std::vector<UnansweredPrompt> unanswered_prompts_;
  std::string v2_agent_name_;
  bool v2_waiting_for_work_ = false;
  bool v2_cancelling_ = false;
  std::string v2_stop_reason_;
  struct Activity {
    enum class Escape { Text, Initial, Intermediate, Csi, String, StringEnd };
    ToolCall tool;
    bool cancellable = false;
    Escape escape = Escape::Text;

    std::string terminal_text(std::string_view bytes);
  };
  Activity& activity(const ActivityId& id);
  std::map<ActivityId, Activity> activities_;
  std::optional<std::vector<ActivityId>> background_;
  std::map<rpc::Id, ActivityId> cancelling_activities_;
  std::optional<std::string> deleting_session_;
  std::optional<std::string> deleted_session_;
  bool supports_images_ = false;
  State state_ = State::Starting;
  std::string status_ = "Initializing ACP v1";
  std::string agent_;
  std::string session_id_;
  SessionMetadata session_metadata_;
  std::int64_t next_id_ = 0;
  std::uint64_t permission_sequence_ = 0;
  std::uint64_t next_elicitation_sequence_ = 0;
  std::optional<rpc::Id> pending_;
  std::optional<rpc::Id> pending_recent_sessions_;
  std::vector<AuthMethod> auth_methods_;
  std::vector<Command> commands_;
  std::vector<ConfigOption> config_options_;
  AgentSettings initial_settings_;
  std::vector<Plan> plans_;
  std::optional<ContextUsage> context_usage_;
  std::optional<SessionCost> session_cost_;
  EarlyUpdates early_updates_;
  std::map<std::string, ToolCall, std::less<>> turn_tools_;
  std::deque<PendingPermission> permissions_;
  std::deque<PendingElicitation> elicitations_;
  std::set<std::string, std::less<>> accepted_urls_;
  std::vector<Event> events_;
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
struct glz::meta<mitten::acp_v1::PermissionRequest> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::SessionUpdate> : glz::camel_case {};
