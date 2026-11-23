#pragma once

#include <condition_variable>
#include <future>
#include <memory>

#include "acp_v1.hpp"

namespace mitten {

using SessionHandle = std::uint64_t;
using ConnectionGeneration = std::uint64_t;

struct SessionTarget {
  SessionHandle handle;
  ConnectionGeneration generation;

  auto operator<=>(const SessionTarget&) const = default;
};

class SessionSnapshot {
public:
  SessionSnapshot(SessionTarget target, std::uint64_t revision, const acp_v1::Session& session);

  SessionTarget target() const { return target_; }
  std::uint64_t revision() const { return revision_; }
  acp_v1::Session::State state() const { return state_; }
  std::string_view status() const { return status_; }
  std::string_view cwd() const { return cwd_; }
  std::string_view agent() const { return agent_; }
  std::string_view session_id() const { return session_id_; }
  int protocol_version() const { return protocol_version_; }
  bool can_submit() const { return can_submit_; }
  bool can_cancel() const { return can_cancel_; }
  bool can_delete_sessions() const { return can_delete_sessions_; }
  bool can_reopen_sessions() const { return can_reopen_sessions_; }
  bool can_authenticate() const { return can_authenticate_; }
  bool supports_images() const { return supports_images_; }
  std::size_t pending_prompt_count() const { return pending_prompt_count_; }
  const auto& background() const { return background_; }
  bool can_cancel_activity(const acp_v1::ActivityId& id) const { return cancellable_activities_.contains(id); }
  const auto& commands() const { return commands_; }
  const auto& auth_methods() const { return auth_methods_; }
  const auto& config_options() const { return config_options_; }
  const auto& plans() const { return plans_; }
  const auto& context_usage() const { return context_usage_; }
  const auto& session_cost() const { return session_cost_; }
  const auto& session_metadata() const { return session_metadata_; }
  const auto& unanswered_prompts() const { return unanswered_prompts_; }
  const acp_v1::PermissionRequest* permission() const { return permission_ ? &*permission_ : nullptr; }
  const acp_v1::ElicitationForm* form() const { return form_ ? &*form_ : nullptr; }
  const acp_v1::UrlElicitation* url_elicitation() const { return url_elicitation_ ? &*url_elicitation_ : nullptr; }
  std::optional<std::uint64_t> permission_sequence() const { return permission_sequence_; }
  std::optional<std::uint64_t> elicitation_sequence() const { return elicitation_sequence_; }

  struct UnansweredSummary {
    std::uint64_t number;
    std::string session_id;
    std::string text;
  };

private:
  SessionTarget target_;
  std::uint64_t revision_;
  acp_v1::Session::State state_;
  std::string status_;
  std::string cwd_;
  std::string agent_;
  std::string session_id_;
  int protocol_version_;
  bool can_submit_;
  bool can_cancel_;
  bool can_delete_sessions_;
  bool can_reopen_sessions_;
  bool can_authenticate_;
  bool supports_images_;
  std::size_t pending_prompt_count_;
  std::optional<std::vector<acp_v1::ActivityId>> background_;
  std::set<acp_v1::ActivityId> cancellable_activities_;
  std::vector<acp_v1::Command> commands_;
  std::vector<acp_v1::AuthMethod> auth_methods_;
  std::vector<acp_v1::ConfigOption> config_options_;
  std::vector<acp_v1::Plan> plans_;
  std::optional<acp_v1::ContextUsage> context_usage_;
  std::optional<acp_v1::SessionCost> session_cost_;
  acp_v1::SessionMetadata session_metadata_;
  std::vector<UnansweredSummary> unanswered_prompts_;
  std::optional<acp_v1::PermissionRequest> permission_;
  std::optional<acp_v1::ElicitationForm> form_;
  std::optional<acp_v1::UrlElicitation> url_elicitation_;
  std::optional<std::uint64_t> permission_sequence_;
  std::optional<std::uint64_t> elicitation_sequence_;
};

class SessionManager {
public:
  struct Publication {
    std::shared_ptr<const SessionSnapshot> snapshot;
    std::vector<acp_v1::Event> events;
    bool reset_transcript = false;
    std::optional<acp_v1::SessionPage> session_page{};
    std::optional<std::vector<acp_v1::SessionInfo>> recent_sessions{};
    std::optional<std::string> deleted_session{};
  };

  SessionManager(AgentCommand command, std::string cwd, std::string resume_id, std::string protocol_log_path,
                 bool prefer_v2);
  ~SessionManager();

  void start(bool terminal_auth);
  void shutdown();
  void subscribe(std::function<void()> wake);
  Publication read();
  std::shared_ptr<const SessionSnapshot> snapshot() const;

  template <class F>
  auto command(SessionTarget target, F operation)
      -> std::expected<std::invoke_result_t<F, acp_v1::Session&>, std::string> {
    return execute(target, [this, operation = std::move(operation)]() mutable { return operation(session_); });
  }

  std::expected<std::string, std::string> restart(SessionTarget target, AgentCommand command, std::string resume_id,
                                                  bool terminal_auth);
  std::expected<std::optional<std::string>, std::string> reconnect_after_terminal_auth(SessionTarget target);

private:
  template <class F>
  auto execute(SessionTarget target, F operation) -> std::expected<std::invoke_result_t<F>, std::string> {
    using Result = std::invoke_result_t<F>;
    using Reply = std::expected<Result, std::string>;
    auto task = std::make_shared<std::packaged_task<Reply()>>(
        [this, target, operation = std::move(operation)]() mutable -> Reply {
          if (target != target_) return std::unexpected("The session connection changed.");
          if constexpr (std::is_void_v<Result>) {
            operation();
            publish();
            return {};
          } else {
            auto result = operation();
            publish();
            return result;
          }
        });
    auto future = task->get_future();
    if (!post([task = std::move(task)] { (*task)(); })) {
      return std::unexpected("The session manager is shutting down.");
    }
    return future.get();
  }

  bool post(std::function<void()> operation);
  void run();
  void start_transport();
  void wake_transport();
  void publish();
  void notify_subscriber();
  void stop_transport();
  bool drain();

  AgentCommand command_;
  const std::string protocol_log_path_;
  const bool prefer_v2_;
  SessionTarget target_;
  acp_v1::AgentConnection connection_;
  acp_v1::Session session_;
  std::uint64_t revision_ = 0;
  std::uint64_t transcript_epoch_ = 0;
  std::optional<bool> reset_after_open_;

  mutable std::mutex publication_mutex_;
  Publication publication_;
  std::function<void()> subscriber_;
  bool repaint_pending_ = false;

  std::mutex queue_mutex_;
  std::condition_variable work_;
  std::deque<std::function<void()>> queue_;
  bool transport_pending_ = false;
  bool stopping_ = false;
  std::thread executor_;
};

}  // namespace mitten
