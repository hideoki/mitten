#include "acp_session.hpp"

#include <algorithm>
#include <utility>

#include "acp_wire.hpp"

namespace mitten::acp::wire {

struct ListSessionsParams {
  std::optional<std::string_view> cwd;
  std::optional<std::string> cursor;
};

template <class Entry>
struct ListSessionsResult {
  std::optional<std::vector<Entry>> sessions;
  std::optional<std::string> next_cursor;
};

}  // namespace mitten::acp::wire

template <>
struct glz::meta<mitten::acp::SessionInfo> : glz::camel_case {};
template <class Entry>
struct glz::meta<mitten::acp::wire::ListSessionsResult<Entry>> : glz::camel_case {};

namespace mitten::acp {
using namespace wire;

Session::Session(AgentConnection& connection, std::string cwd, std::string resume_id, SessionOptions options,
                 std::vector<UnansweredPrompt> unanswered, SessionHandle handle)
    : connection_(&connection),
      handle_(handle),
      cwd_(std::move(cwd)),
      options_(std::move(options)),
      unanswered_prompts_(std::move(unanswered)) {
  if (!resume_id.empty()) load_target_ = SessionInfo{std::move(resume_id), cwd_, {}, {}};
}

void Session::start(bool terminal_auth) {
  workspace_lookup_pages_ = 0;
  status_ = use_v2() ? "Initializing ACP v2" : "Initializing ACP v1";
  pending_ = connection_->initialize(terminal_auth, handle_);
  if (!pending_) transport_error();
}

void Session::start_v1_fallback() {
  if (!needs_v1_fallback()) return;
  connection_->select_protocol(false);
  start(connection_->terminal_auth());
}

bool Session::finish_negotiation(const rpc::Incoming& response) {
  if (auto result = connection_->negotiate(response); !result) {
    disconnected(std::move(result.error()));
    return false;
  }
  if (needs_v1_fallback()) {
    status_ = "Reconnecting with ACP v1";
    return false;
  }
  return session_closed_ || validate_open();
}

bool Session::validate_open() {
  const auto& caps = connection_->capabilities();
  if (load_target_ && !can_reopen_sessions()) {
    state_ = State::Failed;
    status_ = "Setup failed";
    report("This agent does not support reopening sessions (loadSession or sessionCapabilities.resume).");
    return false;
  }
  if (use_v2() && !options_.mcp_servers.empty()) {
    disconnected("Use ACP v1 for preset MCP servers.");
    return false;
  }
  if (auto prompt = resolve_system_prompt(); !prompt) {
    session_setup_failed(std::move(prompt.error()));
    return false;
  }
  if (!options_.system_prompt.empty() && !caps.system_prompt) {
    session_setup_failed(use_v2() ? "This agent does not support system prompts (session.systemPrompt)."
                                  : "This agent does not support system prompts (sessionCapabilities.systemPrompt).");
    return false;
  }
  const auto* roots = load_target_ ? (load_target_->additional_directories ? &*load_target_->additional_directories
                                                                          : nullptr)
                                   : &options_.additional_directories;
  if (roots && !roots->empty() && !caps.additional_directories) {
    session_setup_failed(use_v2()
        ? "This agent does not support additional workspace roots (session.additionalDirectories)."
        : "This agent does not support additional workspace roots (sessionCapabilities.additionalDirectories).");
    return false;
  }
  for (const auto& server : options_.mcp_servers) {
    if ((server.type == "http" && !caps.http_mcp) || (server.type == "sse" && !caps.sse_mcp)) {
      state_ = State::Failed;
      status_ = "Setup failed";
      report("The agent does not support the " + server.type + " transport for MCP server " + server.name + ".");
      return false;
    }
  }
  return true;
}

void Session::begin_open(std::optional<SessionInfo> target) {
  load_target_ = std::move(target);
  workspace_lookup_pages_ = 0;
  if (validate_open()) open_session();
}

void Session::configure_workspace_roots(std::vector<std::string> roots) {
  if (load_target_) load_target_->additional_directories = std::move(roots);
  else options_.additional_directories = std::move(roots);
}

void Session::configure_system_prompt(const AgentCommand& command, SystemPromptSelection selection) {
  preset_name_ = command.preset_name;
  executable_name_ = command.argv.empty() ? "" : std::filesystem::path(command.argv.front()).filename().string();
  system_prompt_selection_ = std::move(selection);
}

std::expected<void, std::string> Session::resolve_system_prompt() {
  const auto* filled = std::get_if<FilledPromptSnippet>(&system_prompt_selection_);
  if (std::holds_alternative<OmitSystemPrompt>(system_prompt_selection_)) {
    options_.system_prompt.clear();
  } else if (filled || options_.system_prompt_snippet) {
    std::expected<PromptSnippet, std::string> preset;
    if (!filled) {
      const auto& ref = *options_.system_prompt_snippet;
      preset = load_named_prompt_snippet(ref.directory, ref.name);
      if (!preset) return std::unexpected("System prompt: " + preset.error());
    }
    const auto& snippet = filled ? filled->snippet : *preset;
    const auto target_cwd = load_target_ ? std::string_view(load_target_->cwd) : cwd();
    const bool known_session = load_target_ && load_target_->session_id == session_id_;
    const auto settings =
        known_session ? std::span<const ConfigOption>{config_options_} : std::span<const ConfigOption>{};
    const std::string_view preset_name = preset_name_ ? std::string_view(*preset_name_) : std::string_view{};
    const auto context = prompt_snippet_context(agent_name(), preset_name, target_cwd, settings);
    auto expanded =
        filled ? expand_prompt_snippet(snippet, context, filled->values) : expand_prompt_snippet(snippet, context);
    const auto prefix = "System prompt snippet '" + snippet.form.message + "': ";
    if (!expanded) return std::unexpected(prefix + expanded.error());
    if (expanded->empty()) return std::unexpected(prefix + "the expanded prompt is empty.");
    options_.system_prompt = std::move(*expanded);
  }
  options_.system_prompt_snippet.reset();
  system_prompt_selection_ = UsePresetSystemPrompt{};
  return {};
}

void Session::prepare_reopen(AgentConnection& connection, const SessionInfo& saved, const AgentCommand& command,
                             SystemPromptSelection selection, bool reconnect) {
  bind_connection(connection);
  load_target_ = saved;
  options_ = command.session;
  configure_system_prompt(command, std::move(selection));
  if (reconnect && effective_system_prompt_) {
    options_.system_prompt = *effective_system_prompt_;
    options_.system_prompt_snippet.reset();
  }
  restoring_ = true;
  session_closed_ = false;
  retry_session_setup_ = false;
  state_ = State::Starting;
  status_ = "Reopening session";
}

std::string_view Session::attached_id() const {
  if (restoring_ || session_closed_ || state_ == State::Failed) return {};
  return session_id_;
}

bool Session::has_pending_work() const {
  if (!permissions_.empty() || !elicitations_.empty() || !v2_prompts_.empty() || v1_prompt_ ||
      !initial_settings_.empty() || (background_ && !background_->empty()) || activities_.has_pending_cancellations())
    return true;
  return state_ != State::Ready && state_ != State::Closed && state_ != State::Failed &&
         state_ != State::AuthenticationRequired;
}

std::string_view Session::opening_id() const {
  if (state_ == State::LoadingSession && load_target_) return load_target_->session_id;
  return {};
}

const SessionInfo* Session::reserved_session() const {
  if (!load_target_) return nullptr;
  switch (state_) {
    case State::Starting:
    case State::ReviewingRoots:
    case State::LoadingSession:
    case State::AuthenticationRequired:
    case State::Authenticating:
      return &*load_target_;
    default:
      return nullptr;
  }
}

bool Session::stage_open_update(SessionUpdate update, std::optional<std::uint64_t> permission_tool) {
  if (state_ != State::CreatingSession && state_ != State::LoadingSession) return false;
  if (state_ == State::LoadingSession && update.session_id != opening_id()) return false;
  early_updates_.add(std::move(update), permission_tool);
  if (early_updates_.overflow) {
    reject_open("Session updates exceeded the buffer limit before the agent confirmed the session.");
    return false;
  }
  return true;
}

void Session::reject_open(std::string reason) {
  if (restoring_ || (session_id_.empty() && !session_closed_)) {
    if (!cancel_open_interactions()) return;
    // The manager still needs the wire response to release the opening slot.
    pending_.reset();
    early_updates_ = {};
    state_ = State::Failed;
    status_ = "Setup failed";
    report(std::move(reason));
  } else {
    session_setup_failed(std::move(reason));
  }
}

std::optional<std::string> Session::reconnect_after_terminal_authentication(AgentConnection* replacement) {
  const bool terminal_auth = connection_->terminal_auth();
  if (!retry_session_setup_ && !session_id_.empty() && can_reopen_sessions()) {
    load_target_ =
        SessionInfo{session_id_, cwd_, session_metadata_.title, session_metadata_.updated_at, additional_directories()};
    if (effective_system_prompt_) options_.system_prompt = *effective_system_prompt_;
  }
  if (retry_session_setup_) session_closed_ = false;
  retry_session_setup_ = false;
  if (load_target_ && !session_id_.empty()) {
    restoring_ = true;
  } else {
    session_id_.clear();
    clear_session_data();
  }
  clear_interactions();
  early_updates_ = {};
  state_ = State::Starting;
  status_ = "Initializing ACP v1";
  if (replacement) connection_ = replacement;
  start(terminal_auth);
  if (session_closed_) return std::nullopt;
  return load_target_ ? load_target_->session_id : std::string{};
}

bool Session::confirm_options(bool defer) {
  if (!review_options_ || (state_ != State::ReviewingOptions && state_ != State::Ready)) return false;
  review_options_ = false;
  if (state_ == State::Ready) return true;
  std::stable_partition(initial_config_->begin(), initial_config_->end(), [&](const auto& entry) {
    const auto option = std::ranges::find(config_options_, entry.config_id, &ConfigOption::id);
    return entry.config_id == "model" || (option != config_options_.end() && option->category == "model");
  });
  if (defer) {
    state_ = State::Starting;
    status_ = "Waiting to create session";
    return true;
  }
  open_session();
  return state_ == State::CreatingSession;
}

void Session::open_session() {
  if (!load_target_ && review_options_ && !options_unavailable_ && connection_->capabilities().session_options) {
    state_ = State::LoadingOptions;
    status_ = "Loading session settings";
    if (!request("session/options", wire::OptionsRequest{cwd_, wire_workspace_roots()})) transport_error();
    return;
  }
  if (load_target_ && !load_target_->additional_directories && connection_->capabilities().additional_directories) {
    state_ = State::ReviewingRoots;
    if (connection_->capabilities().list && workspace_lookup_pages_ == 0) {
      find_workspace_roots();
    } else {
      status_ = "Review additional workspace roots";
    }
    return;
  }
  if (use_v2()) {
    open_v2_session();
  } else {
    open_v1_session();
  }
}

std::optional<std::vector<std::string>> Session::wire_workspace_roots() const {
  if (!connection_->capabilities().additional_directories) return {};
  if (load_target_) return load_target_->additional_directories;
  return options_.additional_directories;
}

void Session::find_workspace_roots(const std::optional<std::string>& cursor) {
  ++workspace_lookup_pages_;
  status_ = "Looking up additional workspace roots";
  if (!request("session/list", ListSessionsParams{load_target_->cwd, cursor})) transport_error();
}

bool Session::complete_root_review(std::optional<std::vector<std::string>> roots) {
  if (!needs_root_review()) return false;
  if (roots) {
    configure_workspace_roots(std::move(*roots));
    open_session();
  } else {
    session_setup_failed("Reopening cancelled while reviewing additional workspace roots.");
  }
  return true;
}

std::string_view Session::reopen_method() const {
  return connection_->capabilities().load ? "session/load" : "session/resume";
}

std::expected<rpc::Id, std::string> Session::list_sessions(bool all, const std::optional<std::string>& cursor,
                                                         std::string_view directory) {
  if (!connection_->capabilities().list) {
    return std::unexpected("This agent does not support listing sessions.");
  }
  if (state_ != State::Ready && state_ != State::Closed && state_ != State::Running && state_ != State::Cancelling) {
    return std::unexpected("Wait until the agent is ready to list sessions.");
  }
  if (pending_catalog_) cancel_catalog(*pending_catalog_);
  if (connection_->reply_failure()) return std::unexpected("Could not cancel the previous catalog question.");
  const auto cwd = all ? std::nullopt : std::optional<std::string_view>{directory.empty() ? cwd_ : directory};
  auto sent = connection_->request_checked("session/list", ListSessionsParams{cwd, cursor}, handle_);
  if (!sent) return std::unexpected("Could not send the catalog query. " + std::string(sent.error()));
  pending_catalog_ = *sent;
  catalog_reply_.reset();
  return *pending_catalog_;
}

void Session::cancel_catalog(const rpc::Id& query) {
  if (pending_catalog_ != query) return;
  auto pending = std::exchange(pending_catalog_, {});
  connection_->forget_request(*pending);
  cancel_elicitations(pending, false);
}

std::optional<CatalogReply> Session::take_catalog_reply() { return std::exchange(catalog_reply_, {}); }

bool Session::load_session(const SessionInfo& session) {
  if (!can_reopen_sessions()) {
    report("This agent does not support reopening sessions (loadSession or sessionCapabilities.resume).");
    return false;
  }
  if ((state_ != State::Ready && state_ != State::Closed) || !permissions_.empty()) {
    report("Wait until the agent is ready to switch sessions.");
    return false;
  }
  if (session.session_id != session_id_) {
    begin_open(session);
  }
  return state_ != State::Failed;
}

bool Session::new_session() {
  if ((state_ != State::Ready && state_ != State::Closed) || !permissions_.empty()) {
    report("Wait until the agent is idle to create a session.");
    return false;
  }
  open_session();
  return state_ == State::CreatingSession;
}

bool Session::close_session() {
  if (!connection_->capabilities().close) {
    report("This agent does not support closing sessions.");
    return false;
  }
  if (state_ != State::Ready || !permissions_.empty()) {
    report(state_ == State::Closed ? "There is no open session."
                                   : "Wait until the agent is idle to close the session.");
    return false;
  }
  if (!request("session/close", SessionId{session_id_})) {
    transport_error();
    return false;
  }
  state_ = State::ClosingSession;
  status_ = "Closing session";
  return true;
}

bool Session::delete_session(std::string_view session_id) {
  if (!connection_->capabilities().delete_session || session_id.empty() ||
      (state_ != State::Ready && state_ != State::Closed))
    return false;
  if (!request("session/delete", SessionId{std::string(session_id)})) {
    report("Could not send the session deletion request to the agent.");
    return false;
  }
  deleting_session_ = session_id;
  state_ = State::DeletingSession;
  status_ = "Deleting session";
  return true;
}

std::optional<std::string> Session::take_deleted_session() { return std::exchange(deleted_session_, {}); }

bool Session::can_set_title() const {
  return connection_->capabilities().set_title && state_ != State::Starting && state_ != State::Failed &&
         state_ != State::AuthenticationRequired && state_ != State::Authenticating && state_ != State::LoggingOut;
}

bool Session::set_title(TitleTarget target, std::string title) {
  if (!can_set_title() || target.session_id.empty() || title.empty()) return false;
  auto sent = connection_->request("session/set_title", SetTitleParams{target.session_id, std::move(title)}, handle_);
  if (!sent) {
    report("Could not send the session title to the agent.");
    return false;
  }
  pending_titles_.emplace(std::move(*sent), std::move(target));
  return true;
}

void Session::fail_pending_titles() {
  for (auto& [id, target] : std::exchange(pending_titles_, {})) {
    title_changes_.push_back(
        {std::move(target),
         std::unexpected("The agent connection ended before the agent confirmed the title. It may have saved it.")});
  }
}

bool Session::has_pending_title(std::string_view session_id) const {
  return std::ranges::any_of(pending_titles_, [&](const auto& entry) { return entry.second.session_id == session_id; });
}

void Session::apply_title(std::string_view session_id, const std::string& title) {
  if (session_id.empty()) return;
  if (session_id == session_id_) session_metadata_.title = title;
  if (load_target_ && load_target_->session_id == session_id) load_target_->title = title;
}

void Session::clear_session_data(bool preserve_turn_timing) {
  awaiting_first_prompt_ = true;
  if (!preserve_turn_timing) turn_timing_.reset();
  session_metadata_ = {};
  commands_.clear();
  config_options_.clear();
  initial_settings_.clear();
  plans_.clear();
  context_usage_.reset();
  session_cost_.reset();
  clear_turn_state();
}

void Session::clear_turn_state() {
  foreground_ = Foreground::Idle;
  v2_stop_reason_.clear();
  v2_cancelling_ = false;
  v2_waiting_for_work_ = false;
  v2_prompts_.clear();
  v1_prompt_.reset();
  turn_tools_.clear();
  activities_.clear();
  background_.reset();
}

void Session::clear_interactions() {
  permissions_.clear();
  elicitations_.clear();
  accepted_urls_.clear();
}

bool Session::cancel_open_interactions() {
  return cancel_permissions() && cancel_elicitations(pending_, restoring_ || session_id_.empty());
}

void Session::session_setup_failed(std::string error) {
  if (!cancel_open_interactions()) return;
  pending_.reset();
  if (restoring_ || (session_id_.empty() && !session_closed_)) {
    disconnected(std::move(error));
    return;
  }
  load_target_.reset();
  early_updates_ = {};
  status_ = session_closed_                    ? "Session closed"
            : state_ == State::CreatingSession ? "Ready · new session failed"
            : connection_->capabilities().load ? "Ready · load failed"
                                               : "Ready · resume failed";
  state_ = session_closed_ ? State::Closed : State::Ready;
  if (use_v2() && !session_closed_ && foreground_ != Foreground::Idle) refresh_v2_turn_state();
  report(std::move(error));
}

void Session::EarlyUpdates::add(SessionUpdate update, std::optional<std::uint64_t> permission_tool) {
  constexpr std::size_t MAX_UPDATES = 65536;
  constexpr std::size_t MAX_BYTES = 64 * 1024 * 1024;
  if (overflow) return;
  const auto size = update.session_id.size() + update.update.str.size();
  if (updates.size() >= MAX_UPDATES || size > MAX_BYTES - bytes) {
    updates.clear();
    overflow = true;
    return;
  }
  bytes += size;
  updates.push_back({std::move(update), permission_tool});
}

void Session::session_ready(std::string session_id) {
  const bool replaying = state_ == State::LoadingSession && connection_->capabilities().load;
  session_closed_ = false;
  restoring_ = false;
  session_id_ = std::move(session_id);
  effective_system_prompt_ = options_.system_prompt;
  for (const auto& entry : std::exchange(early_updates_, {}).updates) {
    on_session_update(entry.update, replaying);
  }
  state_ = State::Ready;
  status_ = "Ready";
  for (auto& permission : permissions_) record_permission(permission);
}

void Session::restore_idle_state() {
  state_ = session_closed_ ? State::Closed : State::Ready;
  status_ = session_closed_ ? "Session closed" : "Ready";
  if (use_v2() && !session_closed_) refresh_v2_turn_state();
}

void Session::receive(std::string_view line) {
  if (use_v2() && (needs_v1_fallback() || state_ == State::Failed)) return;
  auto frame = connection_->decode(line);
  if (frame.fatal) {
    disconnected(std::move(frame.diagnostic));
    return;
  }
  if (!frame.diagnostic.empty()) report(std::move(frame.diagnostic));
  if (!frame.message) return;
  apply(*frame.message);
}

void Session::on_options_response(const rpc::Incoming& message) {
  pending_.reset();
  if (!cancel_elicitations(message.id, false)) return;
  if (message.error) {
    if (message.error->code == -32601) {
      report("The agent does not implement session/options. Reviewing settings after session creation.");
      options_unavailable_ = true;
      open_session();
    } else {
      session_setup_failed("Agent error " + std::to_string(message.error->code) + ": " + message.error->message);
    }
    return;
  }
  auto result = rpc::read<wire::SessionConfig>(message.result.str);
  if (!result) {
    session_setup_failed("Invalid session/options response");
    return;
  }
  if (result->config_options) replace_config(*result->config_options);
  state_ = State::ReviewingOptions;
  status_ = "Review session settings";
  initial_config_.emplace();
  for (const auto& [id, value] : options_.agent_settings) {
    const auto option = std::ranges::find(config_options_, id, &ConfigOption::id);
    auto type = use_v2() ? std::optional<std::string>{"id"} : std::nullopt;
    if (std::holds_alternative<bool>(value)) type = "boolean";
    initial_config_->push_back({id, std::move(type), value});
    if (option != config_options_.end() && std::ranges::contains(option->choices, value, &ConfigChoice::value))
      option->current = value;
  }
}

void Session::apply(const rpc::Incoming& message) {
  if (!message.method) {
    const bool requires_v1_auth = !use_v2() && message.error && message.error->code == AUTH_REQUIRED;
    if (state_ == State::LoadingOptions && pending_ && message.id == pending_ && !requires_v1_auth) {
      on_options_response(message);
      return;
    }
    if (on_workspace_roots_response(message)) return;
    if (use_v2())
      on_v2_response(message);
    else
      on_response(message);
  } else if (message.id) {
    on_request(*message.id, *message.method, message.params.str);
  } else if (use_v2()) {
    on_v2_notification(*message.method, message.params.str);
  } else {
    on_notification(*message.method, message.params.str);
  }
}

namespace {

std::optional<SessionPage> read_session_page(std::string_view payload, bool use_v2) {
  std::optional<SessionPage> page;
  if (use_v2) {
    if (auto result = rpc::read<ListSessionsResult<rpc::Raw>>(payload); result && result->sessions) {
      page.emplace(SessionPage{{}, std::move(result->next_cursor)});
      for (const auto& item : *result->sessions) {
        if (auto entry = rpc::read<SessionInfo>(item.str)) page->sessions.push_back(std::move(*entry));
      }
    }
  } else if (auto result = rpc::read<ListSessionsResult<SessionInfo>>(payload); result && result->sessions) {
    page = SessionPage{std::move(*result->sessions), std::move(result->next_cursor)};
  }
  if (page) {
    std::erase_if(page->sessions, [](const SessionInfo& entry) {
      return entry.session_id.empty() || (!entry.cwd.empty() && !entry.cwd.starts_with('/')) ||
             entry.cwd.contains('\0');
    });
    for (auto& entry : page->sessions) {
      if (!entry.additional_directories) continue;
      std::vector<std::string> roots;
      bool valid = true;
      for (std::string_view path : *entry.additional_directories) {
        if (!path.starts_with('/') || path.contains('\0')) {
          valid = false;
          break;
        }
        while (path.size() > 1 && path.ends_with('/')) path.remove_suffix(1);
        if (path != entry.cwd && !std::ranges::contains(roots, path)) roots.emplace_back(path);
      }
      if (valid) entry.additional_directories = std::move(roots);
      else entry.additional_directories.reset();
    }
  }
  return page;
}

}  // namespace

bool Session::on_workspace_roots_response(const rpc::Incoming& message) {
  if (state_ != State::ReviewingRoots || !pending_ || message.id != pending_) return false;
  pending_.reset();
  if (!cancel_elicitations(message.id, false)) return true;
  if (!message.error) {
    if (auto page = read_session_page(message.result.str, use_v2())) {
      const auto found = std::ranges::find_if(page->sessions, [this](const auto& entry) {
        return entry.session_id == load_target_->session_id && (entry.cwd.empty() || entry.cwd == load_target_->cwd);
      });
      if (found != page->sessions.end()) {
        if (found->additional_directories) {
          complete_root_review(std::move(found->additional_directories));
          return true;
        }
      } else if (page->next_cursor && !page->next_cursor->empty() && workspace_lookup_pages_ < 3) {
        find_workspace_roots(page->next_cursor);
        return true;
      }
    }
  }
  status_ = "Review additional workspace roots";
  return true;
}

bool Session::on_session_list_response(const rpc::Incoming& message) {
  if (!pending_catalog_ || message.id != pending_catalog_) return false;
  pending_catalog_.reset();
  if (!cancel_elicitations(message.id, false)) return true;
  if (message.error) {
    if (!use_v2() && state_ == State::Closed && message.error->code == AUTH_REQUIRED) {
      report_authentication_required("Agent: " + message.error->message);
    }
    catalog_reply_ = CatalogReply{
        *message.id, std::unexpected("Agent error " + std::to_string(message.error->code) + ": " + message.error->message)};
  } else if (auto page = read_session_page(message.result.str, use_v2())) {
    catalog_reply_ = CatalogReply{*message.id, std::move(*page)};
  } else {
    catalog_reply_ = CatalogReply{*message.id, std::unexpected("Invalid session/list response")};
  }
  return true;
}

bool Session::on_set_title_response(const rpc::Incoming& message) {
  const auto pending = message.id ? pending_titles_.find(*message.id) : pending_titles_.end();
  if (pending == pending_titles_.end()) return false;
  auto target = std::move(pending->second);
  pending_titles_.erase(pending);
  if (!cancel_elicitations(message.id, false)) return true;
  if (message.error) {
    title_changes_.push_back({std::move(target), std::unexpected("Agent error " + std::to_string(message.error->code) +
                                                                 ": " + message.error->message)});
  } else if (auto result = rpc::read<SetTitleResult>(message.result.str); result && result->title) {
    // Session IDs are unambiguous on the sending connection. The manager applies the title to other buffers.
    apply_title(target.session_id, *result->title);
    title_changes_.push_back({std::move(target), std::move(*result->title)});
  } else {
    title_changes_.push_back({std::move(target), std::unexpected("Invalid session/set_title response")});
  }
  return true;
}

void Session::on_session_end_response(const rpc::Incoming& message) {
  const bool closing = state_ == State::ClosingSession;
  const auto method = closing ? "session/close" : "session/delete";
  auto target = std::exchange(deleting_session_, {});
  const bool already_absent = message.error && message.error->code == SESSION_NOT_FOUND;
  if (message.error && !already_absent) {
    report("Agent error " + std::to_string(message.error->code) + ": " + message.error->message);
  } else if (!already_absent && !rpc::read<EmptySessionResult>(message.result.str)) {
    report("Invalid " + std::string(method) + " response");
  } else {
    if (closing || target == session_id_) {
      if (!cancel_permissions() || !cancel_elicitations({}, true)) return;
      session_id_.clear();
      session_closed_ = true;
      clear_transcript();
      clear_session_data();
    }
    if (closing) {
      report(connection_->capabilities().list && can_reopen_sessions()
                 ? "Session closed. Use M-x switch-session to reopen it."
                 : "Session closed.");
    } else {
      deleted_session_ = std::move(target);
    }
  }
  restore_idle_state();
}

void Session::transport_error() {
  if (!cancel_permissions()) return;
  while (!elicitations_.empty()) {
    const auto& pending = elicitations_.front();
    if (!send_elicitation_answer(pending.id, FormAction::Cancel)) return;
    if (pending.recorded) emit(InteractionResolved{pending.history_id(), InteractionResolved::Outcome::Cancelled});
    elicitations_.pop_front();
  }
  disconnected("Could not send a JSON-RPC message to the agent");
}

void Session::disconnected(std::string reason) {
  finish_turn_timing();
  if (v1_prompt_) mark_uncertain(std::move(*std::exchange(v1_prompt_, {})));
  for (auto& [id, prompt] : v2_prompts_) mark_uncertain(std::move(prompt.submission));
  v2_prompts_.clear();
  background_.reset();
  activities_.clear_pending_cancellations();
  state_ = State::Failed;
  status_ = "Disconnected";
  pending_.reset();
  connection_->clear_pending(handle_);
  initial_settings_.clear();
  pending_catalog_.reset();
  catalog_reply_.reset();
  fail_pending_titles();
  for (const auto& pending : permissions_) {
    if (pending.recorded)
      emit(InteractionResolved{{InteractionId::Kind::Permission, pending.sequence},
                               InteractionResolved::Outcome::Interrupted});
  }
  for (const auto& pending : elicitations_) {
    if (pending.recorded) emit(InteractionResolved{pending.history_id(), InteractionResolved::Outcome::Interrupted});
  }
  clear_interactions();
  early_updates_ = {};
  report(std::move(reason));
}

void Session::mark_uncertain(UnansweredPrompt prompt) {
  report("The agent may have received this prompt. Reopen the session and use M-x retry-prompt to review it:\n" +
         prompt.text);
  unanswered_prompts_.push_back(std::move(prompt));
}

void Session::report(std::string text) { emit(Message{Message::Role::System, std::move(text)}); }

void Session::emit(Event event) { events_.push_back(std::move(event)); }

void Session::clear_transcript() {
  ++transcript_epoch_;
  events_.clear();
}

std::vector<Event> Session::take_events() { return std::exchange(events_, {}); }

}  // namespace mitten::acp
