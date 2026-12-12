#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "acp_types.hpp"
#include "agent_config.hpp"
#include "elicitation.hpp"
#include "prompt_snippet.hpp"
#include "rpc_types.hpp"
#include "session_publication.hpp"
#include "session_types.hpp"

namespace mitten {

class EventTrace;

// Restricts a submission to an idle buffer that still shows this session. The executor checks it against the live
// session in the same operation as the submission, so a stale snapshot cannot send a scheduled prompt to a busy,
// waiting or replaced conversation.
struct IdleSubmission {
  std::string session_id;
};

struct SessionOpenOptions {
  bool review_settings = false;
  std::optional<std::vector<std::string>> roots{};
  SystemPromptSelection system_prompt{};
};

class SessionManager {
public:
  using DebugSnapshot = SessionDebugSnapshot;
  using Publication = SessionPublication;

  SessionManager(AgentCommand command, std::string cwd, std::string resume_id, std::string protocol_log_path,
                 bool prefer_v2, AgentDeadlines deadlines = {},
                 std::optional<std::vector<std::string>> startup_roots = {});
  ~SessionManager();

  void start(bool terminal_auth, bool catalog_only = false);
  void shutdown();
  void subscribe(std::function<void()> wake);
  Publication read(SessionHandle handle = 0);
  std::map<SessionHandle, Publication> read_all();
  std::shared_ptr<const SessionSnapshot> snapshot(SessionHandle handle = 0) const;
  bool request_debug_snapshot(SessionHandle active, std::uint64_t request);
  std::optional<DebugSnapshot> take_debug_snapshot();
  EventTrace& event_trace();
  std::expected<SessionHandle, std::string> open(SessionTarget invoking, std::string cwd,
                                                 std::optional<acp::SessionInfo> saved = {},
                                                 SessionOpenOptions options = {});
  std::expected<void, std::string> complete_root_review(SessionTarget target,
                                                        std::optional<std::vector<std::string>> roots);
  // With `idle`, a rejected precondition returns its reason as the error and nothing is sent.
  std::expected<bool, std::string> submit_prompt(SessionTarget target, std::string prompt,
                                                 std::span<const acp::Content> attachments = {},
                                                 std::optional<IdleSubmission> idle = {});
  std::expected<bool, std::string> retry_prompt(SessionTarget target, std::uint64_t number);
  std::expected<void, std::string> cancel_turn(SessionTarget target);
  std::expected<bool, std::string> cancel_activity(SessionTarget target, const acp::ActivityId& activity);
  std::expected<void, std::string> cancel_creation(SessionTarget target);
  std::expected<bool, std::string> confirm_options(SessionTarget target);
  std::expected<bool, std::string> set_config(SessionTarget target, std::string_view id,
                                              const acp::ConfigValue& value);
  std::expected<rpc::Id, std::string> list_sessions(SessionTarget target, bool all,
                                                    const std::optional<std::string>& cursor = {},
                                                    std::string_view directory = {});
  std::expected<void, std::string> authenticate(SessionTarget target, std::string_view method);
  // Reads the account quota of the target's connection. Snapshots of every buffer on it show the result.
  std::expected<void, std::string> refresh_quota(SessionTarget target);

  enum class RestartMode { Reopen, NewSession };

  std::expected<SessionHandle, std::string> restart(SessionTarget target, AgentCommand command, RestartMode mode,
                                                    bool terminal_auth, bool force = false);
  std::expected<void, std::string> close(SessionTarget target);
  std::expected<SessionTarget, std::string> open_catalog(SessionTarget invoking, std::string cwd);
  void close_catalog(SessionTarget target, std::optional<rpc::Id> query, bool retain = false);
  std::expected<AgentCommand, std::string> connection_command(SessionTarget target);
  std::expected<bool, std::string> delete_history(SessionTarget target, std::string id);
  std::expected<bool, std::string> set_title(SessionTarget target, acp::TitleTarget title_target, std::string title);
  std::vector<SessionTitleChange> take_title_changes();
  std::expected<void, std::string> reopen(SessionTarget target, bool terminal_auth = false,
                                          SessionOpenOptions options = {});
  std::expected<void, std::string> begin_terminal_auth(SessionTarget target);
  std::expected<void, std::string> finish_terminal_auth(SessionTarget target, bool success);
  std::expected<void, std::string> logout(SessionTarget target);
  std::expected<void, std::string> choose_permission(SessionTarget target, std::uint64_t sequence,
                                                     std::optional<std::size_t> option);
  std::expected<void, std::string> answer_elicitation(SessionTarget target, std::uint64_t sequence,
                                                      acp::FormAction action,
                                                      std::optional<acp::FormValues> values);

private:
  class Impl;
  const std::unique_ptr<Impl> impl_;
};

}  // namespace mitten
