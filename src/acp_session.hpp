#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "acp_types.hpp"
#include "acp_wire.hpp"
#include "activity_tracker.hpp"
#include "agent_config.hpp"
#include "agent_connection.hpp"
#include "elicitation.hpp"
#include "json_rpc.hpp"
#include "prompt_snippet.hpp"
#include "session_types.hpp"

namespace mitten::acp {

class Session {
public:
  using State = SessionState;
  using TurnTiming = acp::TurnTiming;

  Session(AgentConnection& connection, std::string cwd, std::string resume_id = {}, SessionOptions options = {},
          std::vector<UnansweredPrompt> unanswered = {}, SessionHandle handle = 0);
  void use_initialized_catalog() {
    session_closed_ = true;
    restore_idle_state();
  }
  void begin_open(std::optional<SessionInfo> target);
  void configure_system_prompt(const AgentCommand& command, SystemPromptSelection selection = {});
  void prepare_reopen(AgentConnection& connection, const SessionInfo& saved, const AgentCommand& command,
                      SystemPromptSelection selection = {}, bool reconnect = false);
  std::string_view attached_id() const;
  bool has_pending_work() const;
  bool can_close_remotely() const { return connection_->capabilities().close; }
  bool opening() const {
    return state_ == State::LoadingOptions || state_ == State::CreatingSession || state_ == State::LoadingSession ||
           state_ == State::ReviewingRoots;
  }
  bool needs_root_review() const { return state_ == State::ReviewingRoots && !pending_; }
  void configure_workspace_roots(std::vector<std::string> roots);
  bool complete_root_review(std::optional<std::vector<std::string>> roots);
  const auto& additional_directories() const { return options_.additional_directories; }
  std::string_view opening_id() const;
  const std::optional<SessionInfo>& load_target() const { return load_target_; }
  const SessionInfo* reserved_session() const;
  bool stage_open_update(SessionUpdate update, std::optional<std::uint64_t> permission_tool = {});
  void reject_open(std::string reason);
  void apply(const rpc::Incoming& message);
  void apply_update(const SessionUpdate& update);
  std::vector<rpc::Id> inbound_requests() const;
  bool has_url_elicitation(std::string_view id) const;
  bool owns_subagent(std::string_view id) const;
  void report(std::string text);
  void start(bool terminal_auth = false);
  void start_catalog(bool terminal_auth) {
    session_closed_ = true;
    start(terminal_auth);
  }
  void bind_connection(AgentConnection& connection) {
    // Request IDs are scoped to a connection.
    if (connection_ != &connection) {
      pending_titles_.clear();
      pending_config_.reset();
    }
    connection_ = &connection;
  }
  bool needs_v1_fallback() const { return connection_->needs_v1_fallback(); }
  void start_v1_fallback();
  int protocol_version() const { return use_v2() ? 2 : 1; }
  std::optional<std::string> reconnect_after_terminal_authentication(AgentConnection* replacement = nullptr);
  bool can_submit() const;
  bool can_cancel() const;
  bool submit(std::string prompt, std::span<const Content> attachments = {});
  const std::vector<UnansweredPrompt>& unanswered_prompts() const { return unanswered_prompts_; }
  std::vector<UnansweredPrompt> take_unanswered_prompts();
  bool retry_prompt(std::uint64_t number);
  std::size_t pending_prompt_count() const { return v2_prompts_.size(); }
  std::expected<void, std::string> cancel();
  const std::optional<std::vector<ActivityId>>& background() const { return background_; }
  std::set<ActivityId> cancellable_activities() const;
  bool can_cancel_activity(const ActivityId& activity) const;
  bool cancel_activity(const ActivityId& activity);
  void authenticate(std::string_view method);
  void logout();
  std::expected<rpc::Id, std::string> list_sessions(bool all, const std::optional<std::string>& cursor = {},
                                                  std::string_view directory = {});
  void cancel_catalog(const rpc::Id& query);
  void cancel_catalog() {
    if (pending_catalog_) cancel_catalog(*pending_catalog_);
  }
  bool new_session();
  bool close_session();
  bool delete_session(std::string_view session_id);
  std::optional<std::string> take_deleted_session();
  bool can_reopen_sessions() const { return connection_->capabilities().load || connection_->capabilities().resume; }
  bool replays_session_history() const {
    return connection_->capabilities().load || (use_v2() && connection_->capabilities().resume);
  }
  bool can_delete_sessions() const { return connection_->capabilities().delete_session; }
  bool can_logout() const { return connection_->capabilities().logout; }
  bool can_set_title() const;
  bool set_title(TitleTarget target, std::string title);
  bool has_pending_title(std::string_view session_id) const;
  bool has_pending_titles() const { return !pending_titles_.empty(); }
  // Moves title requests to a session that takes over this session's handle on the same connection.
  std::map<rpc::Id, TitleTarget> take_pending_titles() { return std::exchange(pending_titles_, {}); }
  void adopt_pending_titles(std::map<rpc::Id, TitleTarget> pending) { pending_titles_.merge(pending); }
  // Reports pending title requests as uncertain failures when their replies can no longer arrive.
  void fail_pending_titles();
  // Applies a title to the attached session or to the saved session being opened.
  void apply_title(std::string_view session_id, const std::string& title);
  std::vector<TitleChange> take_title_changes() { return std::exchange(title_changes_, {}); }
  bool can_authenticate() const;
  // Agents accept configuration changes during a turn. One request runs at a time.
  bool can_set_config() const {
    return initial_settings_.empty() && !pending_config_ &&
           (state_ == State::Ready || state_ == State::Running || state_ == State::Cancelling);
  }
  bool has_pending_config() const { return pending_config_.has_value(); }
  bool load_session(const SessionInfo& session);
  std::optional<CatalogReply> take_catalog_reply();
  bool set_config(std::string_view id, const ConfigValue& value);
  std::expected<void, std::string> choose_permission(std::optional<std::size_t> index);
  const Elicitation* elicitation() const { return next_elicitation(false); }
  const Elicitation* catalog_elicitation() const { return next_elicitation(true); }
  const ElicitationForm* form() const;
  const UrlElicitation* url_elicitation() const;
  std::optional<std::uint64_t> elicitation_sequence() const;
  std::expected<void, std::string> answer_form(FormAction action, FormValues values = {});
  std::expected<void, std::string> answer_url(FormAction action);
  std::expected<void, std::string> answer_elicitation(std::uint64_t sequence, FormAction action,
                                                      std::optional<FormValues> values);
  void receive(std::string_view line);
  void disconnected(std::string reason);

  State state() const { return state_; }
  std::uint64_t completed_turns() const { return completed_turns_; }
  const std::optional<TurnTiming>& turn_timing() const { return turn_timing_; }
  bool awaiting_first_prompt() const { return awaiting_first_prompt_; }
  std::string_view status() const { return status_; }
  std::string_view agent() const { return connection_->agent(); }
  std::string_view agent_name() const {
    return connection_->agent_name().empty() ? std::string_view(executable_name_) : connection_->agent_name();
  }
  std::string_view cwd() const { return cwd_; }
  std::string_view session_id() const { return session_id_; }
  const SessionMetadata& session_metadata() const { return session_metadata_; }
  const std::vector<Command>& commands() const { return commands_; }
  const std::vector<AuthMethod>& auth_methods() const { return connection_->auth_methods(); }
  // Absent when the agent did not advertise quota. The connection's snapshot serves every session on it.
  std::optional<QuotaStatus> quota() const {
    return connection_->capabilities().quota ? std::optional{connection_->quota()} : std::nullopt;
  }
  const std::vector<ConfigOption>& config_options() const { return config_options_; }
  const std::vector<Plan>& plans() const { return plans_; }
  const std::optional<ContextUsage>& context_usage() const { return context_usage_; }
  const std::optional<SessionCost>& session_cost() const { return session_cost_; }
  bool supports_images() const { return connection_->capabilities().images; }
  const PermissionRequest* permission() const;
  std::optional<std::uint64_t> permission_sequence() const;
  std::vector<Event> take_events();
  std::uint64_t transcript_epoch() const { return transcript_epoch_; }

private:
  template <class Params>
  bool request(std::string_view method, const Params& params) {
    return request(method, params, pending_);
  }

  template <class Params>
  bool request(std::string_view method, const Params& params, std::optional<rpc::Id>& pending) {
    pending = connection_->request(method, params, handle_);
    return pending.has_value();
  }

  template <class Params>
  std::optional<rpc::Id> request_prompt(const Params& params) {
    auto result = connection_->request_checked("session/prompt", params, handle_);
    if (result) {
      awaiting_first_prompt_ = false;
      if (!turn_timing_ || turn_timing_->finished_at) {
        turn_timing_ = TurnTiming{std::chrono::steady_clock::now(), std::nullopt};
      }
      return *result;
    }
    report("Could not send prompt. " + std::string(result.error()));
    return {};
  }

  bool use_v2() const { return connection_->use_v2(); }
  bool finish_negotiation(const rpc::Incoming& message);
  bool validate_open();
  void open_session();
  void on_options_response(const rpc::Incoming& message);
  std::string_view reopen_method() const;
  void session_ready(std::string session_id);
  void clear_session_data(bool preserve_turn_timing = false);
  bool cancel_open_interactions();
  void session_setup_failed(std::string error);
  void restore_idle_state();
  bool set_config(std::string_view id, const ConfigValue& value, bool initial);
  void report_authentication_required(std::string reason);
  void authentication_failed(std::string reason);
  // Skips malformed options, or keeps the current options and returns false when reject_malformed is set.
  bool replace_config(const std::vector<rpc::Raw>& options, bool reject_malformed = false);
  void start_initial_settings();
  void apply_initial_settings();
  void replace_v2_commands(const std::vector<rpc::Raw>& commands);
  void on_create_success(const rpc::Incoming& message);
  void on_load_success(const rpc::Incoming& message);
  void on_logout_response(const rpc::Incoming& message);
  void on_response(const rpc::Incoming& message);
  bool on_session_list_response(const rpc::Incoming& message);
  bool on_set_title_response(const rpc::Incoming& message);
  void on_session_end_response(const rpc::Incoming& message);
  bool on_config_response(const rpc::Incoming& message);
  void open_v1_session();
  void open_v2_session();
  std::expected<void, std::string> resolve_system_prompt();
  bool on_workspace_roots_response(const rpc::Incoming& message);
  void find_workspace_roots(const std::optional<std::string>& cursor = {});
  std::optional<std::vector<std::string>> wire_workspace_roots() const;
  void on_v2_notification(std::string_view method, std::string_view params);
  void on_v2_response(const rpc::Incoming& message);
  bool on_v2_prompt_response(const rpc::Incoming& message);
  void on_v2_session_setup(const rpc::Incoming& message);
  void on_v2_update(const SessionUpdate& update, bool replaying = false);
  void apply_v2_usage(std::string_view json);
  const ToolCall* on_v2_tool_update(std::string_view kind, std::string_view payload);
  const ToolCall& merge_v2_tool_patch(std::string tool_call_id, ActivityUpdate patch);
  void on_v2_permission_request(const rpc::Id& id, std::string_view params);
  void on_v2_terminal_update(std::string_view kind, std::string_view payload);
  void on_v2_subagent_update(std::string_view payload, bool replaying);
  void on_v2_subagent_state(std::string_view session_id, std::string_view state);
  void on_v2_background(const rpc::Raw& background);
  bool on_v2_activity_response(const rpc::Incoming& message);
  static std::uint64_t next_prompt_number();
  bool start_v1_prompt(UnansweredPrompt prompt);
  void mark_uncertain(UnansweredPrompt prompt);
  bool submit_v2(std::vector<Content> content, std::string text);
  std::optional<rpc::Id> send_v2_prompt(const UnansweredPrompt& prompt);
  void track_v2_prompt(rpc::Id id, UnansweredPrompt prompt, bool retrying);
  void cancel_v2();
  std::expected<void, std::string_view> send_cancel(const std::string& session_id);
  void refresh_v2_turn_state();
  void on_prompt_response(std::string_view payload);
  void set_turn_ready(std::string status = "Ready");
  // Enters Ready with this status, or SettingConfig until an outstanding configuration request settles.
  void set_idle(std::string status = "Ready");
  void finish_turn_timing();
  void on_request(const rpc::Id& id, std::string_view method, std::string_view params);
  void on_elicitation_request(const rpc::Id& id, std::string_view params);
  void on_elicitation_complete(std::string_view params);
  void on_notification(std::string_view method, std::string_view params);
  void on_cancel_request(std::string_view params);
  void on_session_update(const SessionUpdate& update, bool replaying = false);
  void update_tool(const ToolCall& tool, bool initial = false);
  bool cancel_permissions();
  bool cancel_elicitations(const std::optional<rpc::Id>& request_id, bool include_session);
  bool send_elicitation_answer(const rpc::Id& id, FormAction action, std::optional<FormValues> values = {});
  bool answer_permission(const rpc::Id& id, std::optional<std::string> option);
  void respond_error(const rpc::Id& id, int code, std::string message);
  void transport_error();
  void emit(Event event);
  void clear_transcript();

  struct PendingPermission {
    rpc::Id id;
    std::uint64_t sequence;
    PermissionRequest request;
    bool recorded = false;
  };
  void record_permission(PendingPermission& pending);

  const Elicitation* next_elicitation(bool catalog) const;

  struct PendingElicitation {
    rpc::Id id;
    std::optional<rpc::Id> request_scope;
    Elicitation question;
    bool recorded = false;

    InteractionId history_id() const {
      return {question.form() ? InteractionId::Kind::Form : InteractionId::Kind::Url, question.sequence};
    }
  };
  void record_elicitation(PendingElicitation& pending);

  struct EarlyUpdates {
    struct Entry {
      SessionUpdate update;
      std::optional<std::uint64_t> permission_tool;
    };
    std::vector<Entry> updates;
    std::size_t bytes = 0;
    bool overflow = false;

    void add(SessionUpdate update, std::optional<std::uint64_t> permission_tool = {});
    std::optional<std::size_t> replay_boundary(std::string_view session_id) const;
  };

  enum class Foreground { Idle, Running, RequiresAction, Unknown };
  struct PendingPrompt {
    UnansweredPrompt submission;
    bool awaiting_activity;
    bool cancel_requested = false;
  };
  bool activity_cancellation_available() const;
  // Resets turn execution state. Callers decide separately how to settle outstanding submissions.
  void clear_turn_state();
  // Drops pending permissions and elicitations without answering them or recording their outcome.
  void clear_interactions();

  // Fields are grouped by lifetime. See docs/technical/session-lifecycle.md#session-state-ownership.

  // Binding and setup inputs. They outlive every reset; prepare_reopen and bind_connection replace them.
  AgentConnection* connection_;
  SessionHandle handle_;
  std::string cwd_;
  SessionOptions options_;
  std::optional<std::string> preset_name_;
  std::string executable_name_;
  SystemPromptSelection system_prompt_selection_;
  // Recorded by a successful open and reused for connection restart and terminal sign-in.
  std::optional<std::string> effective_system_prompt_;

  // Submissions with unknown delivery. They outlive disconnects and connection replacement until taken or retried.
  std::vector<UnansweredPrompt> unanswered_prompts_;

  // Lifecycle. pending_ is the one outstanding lifecycle RPC (initialize, open, v1 prompt, close, delete).
  State state_ = State::Starting;
  std::string status_ = "Initializing ACP v1";
  std::optional<rpc::Id> pending_;
  // Target of the session/delete request in pending_. Cleared when its response arrives or sign-in interrupts it.
  std::optional<std::string> deleting_session_;
  bool session_closed_ = false;
  bool restoring_ = false;
  bool retry_session_setup_ = false;
  bool authentication_was_required_ = false;

  // Open transaction. A commit, rejection, or disconnect discards the staged updates; load_target_ survives a
  // failed reopen so the buffer can restart it.
  std::optional<SessionInfo> load_target_;
  int workspace_lookup_pages_ = 0;
  EarlyUpdates early_updates_;
  bool options_unavailable_ = false;
  std::optional<std::vector<wire::InitialConfig>> initial_config_;

  // Attached session data. clear_session_data resets everything except session_id_, which only an open commit, a
  // successful close or deletion, or a non-restoring terminal sign-in reconnect replaces. The old ID and metadata
  // stay available during a restoring or rejected open. A disconnect clears only initial_settings_.
  std::string session_id_;
  SessionMetadata session_metadata_;
  bool awaiting_first_prompt_ = true;
  std::vector<Command> commands_;
  std::vector<ConfigOption> config_options_;
  // Set when a request fails, because the agent may have applied it. The next reported options clear it.
  bool config_unconfirmed_ = false;
  AgentSettings initial_settings_;
  std::vector<Plan> plans_;
  std::optional<ContextUsage> context_usage_;
  std::optional<SessionCost> session_cost_;

  // Turn execution. clear_turn_state resets it with the session data. A disconnect settles submissions as uncertain,
  // clears background work and pending activity cancellations, finishes turn_timing_, and keeps the last reported
  // foreground state. completed_turns_ is a per-buffer counter and is never reset; turn_timing_ survives a
  // restoring reopen.
  Foreground foreground_ = Foreground::Idle;
  std::map<rpc::Id, PendingPrompt> v2_prompts_;
  std::optional<UnansweredPrompt> v1_prompt_;
  bool v2_waiting_for_work_ = false;
  bool v2_cancelling_ = false;
  std::string v2_stop_reason_;
  std::map<std::string, ToolCall, std::less<>> turn_tools_;
  ActivityTracker activities_;
  std::optional<std::vector<ActivityId>> background_;
  std::uint64_t completed_turns_ = 0;
  std::optional<TurnTiming> turn_timing_;

  // Interactions. Pending questions are answered before removal except on disconnect and terminal sign-in
  // reconnect, where clear_interactions drops them. Sequences are monotonic so a stale answer cannot match a
  // newer question.
  std::deque<PendingPermission> permissions_;
  std::deque<PendingElicitation> elicitations_;
  std::set<std::string, std::less<>> accepted_urls_;
  std::uint64_t permission_sequence_ = 0;
  std::uint64_t next_elicitation_sequence_ = 0;

  // Side requests. Catalog, title, and configuration requests run beside lifecycle work and do not use pending_. A
  // disconnect clears the catalog query and configuration request and reports title requests as uncertain failures. Title requests are scoped to the connection
  // and can move to the session that takes over this handle.
  std::optional<rpc::Id> pending_catalog_;
  std::optional<CatalogReply> catalog_reply_;
  std::map<rpc::Id, TitleTarget> pending_titles_;
  // A configuration request runs beside a turn. When the session is idle it holds SettingConfig instead of Ready.
  struct PendingConfig {
    rpc::Id id;
    bool initial = false;  // A preset setting, which must settle before the first prompt.
    std::string idle_status = "Ready";
  };
  std::optional<PendingConfig> pending_config_;
  std::vector<TitleChange> title_changes_;

  // Completed deletion handed off to the manager through take_deleted_session.
  std::optional<std::string> deleted_session_;

  // Transcript output for the manager. clear_transcript starts a new epoch.
  std::uint64_t transcript_epoch_ = 0;
  std::vector<Event> events_;
};

}  // namespace mitten::acp
