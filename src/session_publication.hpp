#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "acp_types.hpp"
#include "agent_config.hpp"
#include "connection_stats.hpp"
#include "elicitation.hpp"
#include "prompt_snippet.hpp"
#include "session_types.hpp"

namespace mitten {

namespace acp {
class Session;
}  // namespace acp

struct AttachedSession {
  const AgentIdentity& agent;
  std::string_view id;
  std::string_view cwd;
  bool matches(const AgentIdentity& catalog_agent, const acp::SessionInfo& entry,
               bool same_shared_connection = false) const {
    return !id.empty() && id == entry.session_id && agent == catalog_agent &&
           (entry.cwd.empty() || cwd == entry.cwd || same_shared_connection);
  }
};

class SessionSnapshot {
public:
  explicit SessionSnapshot(std::string cwd);
  SessionSnapshot(SessionTarget target, std::uint64_t revision, const acp::Session& session,
                  const AgentCommand& command, bool catalog_only, bool agent_stopped, bool cancel_timed_out);

  SessionTarget target() const { return target_; }
  std::uint64_t revision() const { return revision_; }
  acp::SessionState state() const { return state_; }
  std::uint64_t completed_turns() const { return completed_turns_; }
  const auto& turn_timing() const { return turn_timing_; }
  bool awaiting_first_prompt() const { return awaiting_first_prompt_; }
  std::string_view status() const { return status_; }
  std::string_view cwd() const { return cwd_; }
  const auto& additional_directories() const { return additional_directories_; }
  bool needs_root_review() const { return needs_root_review_; }
  AttachedSession attached_session() const { return {identity_, attached_ ? session_id() : std::string_view{}, cwd()}; }
  bool shared_connection() const { return shared_connection_; }
  const AgentIdentity& identity() const { return identity_; }
  std::string_view agent() const { return agent_; }
  std::string_view agent_label() const { return agent_label_; }
  PromptSnippetContext snippet_context() const {
    return prompt_snippet_context(agent_name_, preset_name_, cwd_, config_options_);
  }
  std::string_view session_id() const { return session_id_; }
  bool has_saved_session() const { return has_saved_session_; }
  int protocol_version() const { return protocol_version_; }
  bool catalog_only() const { return catalog_only_; }
  bool agent_stopped() const { return agent_stopped_; }
  bool cancel_timed_out() const { return cancel_timed_out_; }
  bool can_submit() const { return can_submit_; }
  bool can_cancel() const { return can_cancel_; }
  bool can_set_config() const { return can_set_config_; }
  bool has_pending_config() const { return has_pending_config_; }
  bool can_delete_sessions() const { return can_delete_sessions_; }
  bool can_set_title() const { return can_set_title_; }
  bool can_reopen_sessions() const { return can_reopen_sessions_; }
  bool can_authenticate() const { return can_authenticate_; }
  bool supports_images() const { return supports_images_; }
  std::size_t pending_prompt_count() const { return pending_prompt_count_; }
  const auto& background() const { return background_; }
  bool can_cancel_activity(const acp::ActivityId& id) const { return cancellable_activities_.contains(id); }
  const auto& commands() const { return commands_; }
  const auto& auth_methods() const { return auth_methods_; }
  const auto& config_options() const { return config_options_; }
  const auto& plans() const { return plans_; }
  const auto& context_usage() const { return context_usage_; }
  const auto& session_cost() const { return session_cost_; }
  const auto& quota() const { return quota_; }
  const auto& session_metadata() const { return session_metadata_; }
  const auto& unanswered_prompts() const { return unanswered_prompts_; }
  const acp::PermissionRequest* permission() const { return permission_ ? &*permission_ : nullptr; }
  const acp::Elicitation* elicitation() const { return elicitation_ ? &*elicitation_ : nullptr; }
  const acp::Elicitation* catalog_elicitation() const {
    return catalog_elicitation_ ? &*catalog_elicitation_ : nullptr;
  }
  const acp::ElicitationForm* form() const { return elicitation_ ? elicitation_->form() : nullptr; }
  const acp::UrlElicitation* url_elicitation() const { return elicitation_ ? elicitation_->url() : nullptr; }
  std::optional<std::uint64_t> permission_sequence() const { return permission_sequence_; }
  std::optional<std::uint64_t> elicitation_sequence() const {
    return elicitation_ ? std::optional{elicitation_->sequence} : std::nullopt;
  }
  bool changed_interaction_or_state(const SessionSnapshot* previous) const;

  struct UnansweredSummary {
    std::uint64_t number;
    std::string session_id;
    std::string text;
  };

private:
  SessionTarget target_;
  std::uint64_t revision_ = 0;
  acp::SessionState state_ = acp::SessionState::Closed;
  std::uint64_t completed_turns_ = 0;
  std::optional<acp::TurnTiming> turn_timing_;
  bool awaiting_first_prompt_ = false;
  std::string status_;
  std::string cwd_;
  std::vector<std::string> additional_directories_;
  bool needs_root_review_ = false;
  bool attached_ = false;
  bool shared_connection_ = false;
  AgentIdentity identity_;
  std::string agent_;
  std::string agent_label_;
  std::string agent_name_;
  std::string preset_name_;
  std::string session_id_;
  bool has_saved_session_ = false;
  int protocol_version_ = 1;
  bool catalog_only_ = false;
  bool agent_stopped_ = false;
  bool cancel_timed_out_ = false;
  bool can_submit_ = false;
  bool can_cancel_ = false;
  bool can_set_config_ = false;
  bool has_pending_config_ = false;
  bool can_delete_sessions_ = false;
  bool can_set_title_ = false;
  bool can_reopen_sessions_ = false;
  bool can_authenticate_ = false;
  bool supports_images_ = false;
  std::size_t pending_prompt_count_ = 0;
  std::optional<std::vector<acp::ActivityId>> background_;
  std::set<acp::ActivityId> cancellable_activities_;
  std::vector<acp::Command> commands_;
  std::vector<acp::AuthMethod> auth_methods_;
  std::vector<acp::ConfigOption> config_options_;
  std::vector<acp::Plan> plans_;
  std::optional<acp::ContextUsage> context_usage_;
  std::optional<acp::SessionCost> session_cost_;
  std::optional<acp::QuotaStatus> quota_;
  acp::SessionMetadata session_metadata_;
  std::vector<UnansweredSummary> unanswered_prompts_;
  std::optional<acp::PermissionRequest> permission_;
  std::optional<acp::Elicitation> elicitation_;
  std::optional<acp::Elicitation> catalog_elicitation_;
  std::optional<std::uint64_t> permission_sequence_;
};

struct SessionDebugSnapshot {
  enum class Failure { None, Transport, Protocol, Timeout, Setup };
  struct BufferInfo {
    SessionTarget target;
    acp::SessionState state;
    bool catalog;
  };
  struct ConnectionInfo {
    ConnectionGeneration generation;
    int protocol_version;
    bool active;
    bool agent_stopped;
    bool changing;
    bool cancel_timed_out;
    Failure failure;
    std::size_t queued_opens;
    std::size_t incoming_requests;
    RpcRequestStats requests;
    std::optional<TransportQueueStats> queues;
  };
  struct ManagerQueues {
    std::size_t operations;
    std::size_t transport_notifications;
  };
  std::uint64_t request;
  std::chrono::milliseconds collection_delay;
  std::size_t buffer_count;
  std::size_t connection_count;
  std::vector<BufferInfo> buffers{};
  std::optional<ConnectionInfo> active_connection{};
  std::optional<ManagerQueues> manager_queues{};
};

struct SessionPublication {
  std::shared_ptr<const SessionSnapshot> snapshot;
  std::vector<acp::Event> events;
  bool reset_transcript = false;
  std::optional<acp::CatalogReply> catalog_reply{};
  std::optional<std::string> deleted_session{};
};

// Title outcomes outlive the buffer that sent them, such as a dismissed or promoted catalog.
struct SessionTitleChange {
  AgentIdentity agent;
  acp::TitleChange change;
};

}  // namespace mitten
