#include "session_manager.hpp"

#include <atomic>
#include <iterator>
#include <utility>

namespace mitten {
namespace {

using acp_v1::Session;
using State = Session::State;

SessionHandle next_handle() {
  static std::atomic<SessionHandle> sequence{0};
  return ++sequence;
}

ConnectionGeneration next_generation() {
  static std::atomic<ConnectionGeneration> sequence{0};
  return ++sequence;
}

template <class T>
std::optional<T> copy_question(const T* question) {
  if (!question) return {};
  return *question;
}

}  // namespace

SessionSnapshot::SessionSnapshot(SessionTarget target, std::uint64_t revision, const Session& session)
    : target_(target),
      revision_(revision),
      state_(session.state()),
      status_(session.status()),
      cwd_(session.cwd()),
      agent_(session.agent()),
      session_id_(session.session_id()),
      protocol_version_(session.protocol_version()),
      can_submit_(session.can_submit()),
      can_cancel_(session.can_cancel()),
      can_delete_sessions_(session.can_delete_sessions()),
      can_reopen_sessions_(session.can_reopen_sessions()),
      can_authenticate_(session.can_authenticate()),
      supports_images_(session.supports_images()),
      pending_prompt_count_(session.pending_prompt_count()),
      background_(session.background()),
      commands_(session.commands()),
      auth_methods_(session.auth_methods()),
      config_options_(session.config_options()),
      plans_(session.plans()),
      context_usage_(session.context_usage()),
      session_cost_(session.session_cost()),
      session_metadata_(session.session_metadata()),
      permission_(copy_question(session.permission())),
      form_(copy_question(session.form())),
      url_elicitation_(copy_question(session.url_elicitation())),
      permission_sequence_(session.permission_sequence()),
      elicitation_sequence_(session.elicitation_sequence()) {
  if (protocol_version_ == 2 && can_submit_) {
    for (const auto& id : session.transcript().tools()) {
      if (session.can_cancel_activity(id)) cancellable_activities_.insert(id);
    }
  }
  unanswered_prompts_.reserve(session.unanswered_prompts().size());
  for (const auto& prompt : session.unanswered_prompts()) {
    unanswered_prompts_.push_back({prompt.number, prompt.session_id, prompt.text});
  }
}

SessionManager::SessionManager(AgentCommand command, std::string cwd, std::string resume_id,
                               std::string protocol_log_path, bool prefer_v2)
    : command_(std::move(command)),
      protocol_log_path_(std::move(protocol_log_path)),
      prefer_v2_(prefer_v2),
      target_{next_handle(), next_generation()},
      connection_(prefer_v2_),
      session_(connection_, std::move(cwd), std::move(resume_id), command_.session) {
  publish();
  executor_ = std::thread([this] { run(); });
}

SessionManager::~SessionManager() { shutdown(); }

void SessionManager::start(bool terminal_auth) {
  post([this, terminal_auth] {
    start_transport();
    session_.start(terminal_auth);
    publish();
  });
}

void SessionManager::shutdown() {
  subscribe({});
  {
    std::lock_guard lock(queue_mutex_);
    stopping_ = true;
  }
  work_.notify_one();
  if (executor_.joinable()) executor_.join();
}

bool SessionManager::post(std::function<void()> operation) {
  {
    std::lock_guard lock(queue_mutex_);
    if (stopping_) return false;
    queue_.push_back(std::move(operation));
  }
  work_.notify_one();
  return true;
}

void SessionManager::wake_transport() {
  {
    std::lock_guard lock(queue_mutex_);
    transport_pending_ = true;
  }
  work_.notify_one();
}

void SessionManager::start_transport() {
  connection_.replace_transport(command_, [this] { wake_transport(); }, protocol_log_path_);
}

void SessionManager::stop_transport() {
  auto batch = connection_.stop_transport();
  for (const auto& message : batch.messages) session_.receive(message);
  if (!batch.disconnect_reason.empty()) session_.disconnected(std::move(batch.disconnect_reason));
  if (!batch.messages.empty() || session_.state() == State::Failed) publish();
}

bool SessionManager::drain() {
  constexpr std::size_t BATCH_LIMIT = 64;
  auto batch = connection_.drain(BATCH_LIMIT);
  if (batch.messages.empty() && batch.disconnect_reason.empty()) return false;

  for (const auto& message : batch.messages) {
    session_.receive(message);
    if (session_.needs_v1_fallback()) break;
  }
  if (session_.needs_v1_fallback()) {
    connection_.stop_transport();
    target_.generation = next_generation();
    start_transport();
    session_.start_v1_fallback();
    batch.more = false;
  } else if (!batch.disconnect_reason.empty()) {
    session_.disconnected(std::move(batch.disconnect_reason));
  }
  publish();
  return batch.more;
}

void SessionManager::run() {
  bool more = false;
  for (;;) {
    std::function<void()> operation;
    bool transport_ready;
    {
      std::unique_lock lock(queue_mutex_);
      work_.wait(lock, [&] { return stopping_ || more || transport_pending_ || !queue_.empty(); });
      if (queue_.empty() && stopping_) break;
      transport_ready = std::exchange(transport_pending_, false) || more;
      if (!queue_.empty()) {
        operation = std::move(queue_.front());
        queue_.pop_front();
      }
    }
    more = transport_ready && drain();
    if (operation) operation();
  }
  stop_transport();
}

void SessionManager::publish() {
  Publication next{
      .snapshot = std::make_shared<SessionSnapshot>(target_, ++revision_, session_),
      .events = session_.take_events(),
      .reset_transcript = std::exchange(transcript_epoch_, session_.transcript_epoch()) != session_.transcript_epoch(),
      .session_page = session_.take_session_page(),
      .recent_sessions = session_.take_recent_sessions(),
      .deleted_session = session_.take_deleted_session()};
  if (reset_after_open_ && !session_.session_id().empty()) {
    next.reset_transcript |= *reset_after_open_ || session_.replays_session_history();
    reset_after_open_.reset();
  }
  std::lock_guard lock(publication_mutex_);
  publication_.snapshot = std::move(next.snapshot);
  if (next.reset_transcript) {
    publication_.events.clear();
    publication_.reset_transcript = true;
  }
  publication_.events.insert(publication_.events.end(), std::make_move_iterator(next.events.begin()),
                             std::make_move_iterator(next.events.end()));
  if (next.session_page) publication_.session_page = std::move(next.session_page);
  if (next.recent_sessions) publication_.recent_sessions = std::move(next.recent_sessions);
  if (next.deleted_session) publication_.deleted_session = std::move(next.deleted_session);
  notify_subscriber();
}

void SessionManager::subscribe(std::function<void()> wake) {
  std::lock_guard lock(publication_mutex_);
  subscriber_ = std::move(wake);
  repaint_pending_ = false;
  notify_subscriber();
}

void SessionManager::notify_subscriber() {
  if (!subscriber_ || repaint_pending_) return;
  repaint_pending_ = true;
  subscriber_();
}

SessionManager::Publication SessionManager::read() {
  std::lock_guard lock(publication_mutex_);
  repaint_pending_ = false;
  auto published = std::exchange(publication_, {});
  publication_.snapshot = published.snapshot;
  return published;
}

std::shared_ptr<const SessionSnapshot> SessionManager::snapshot() const {
  std::lock_guard lock(publication_mutex_);
  return publication_.snapshot;
}

std::expected<std::string, std::string> SessionManager::restart(SessionTarget target, AgentCommand command,
                                                                std::string resume_id, bool terminal_auth) {
  auto reply = execute(
      target,
      [this, command = std::move(command), resume_id = std::move(resume_id),
       terminal_auth]() mutable -> std::expected<std::string, std::string> {
        const auto state = session_.state();
        if (state != State::Ready && state != State::Closed && state != State::Failed &&
            state != State::AuthenticationRequired) {
          return std::unexpected("Wait until the agent is idle to restart it.");
        }
        if (state == State::Ready && !resume_id.empty() && !session_.can_reopen_sessions()) {
          return std::unexpected(
              "This agent does not support reopening sessions. Use M-x restart-agent new to start a new conversation.");
        }
        const auto cwd = std::string(session_.cwd());
        stop_transport();
        command_ = std::move(command);
        target_.generation = next_generation();
        connection_.select_protocol(prefer_v2_);
        reset_after_open_ = resume_id.empty();
        session_ = Session(connection_, cwd, resume_id, command_.session, session_.take_unanswered_prompts());
        transcript_epoch_ = 0;
        start_transport();
        session_.start(terminal_auth);
        return resume_id;
      });
  if (!reply) return std::unexpected(std::move(reply.error()));
  return std::move(*reply);
}

std::expected<std::optional<std::string>, std::string> SessionManager::reconnect_after_terminal_auth(
    SessionTarget target) {
  auto reply = execute(target, [this]() -> std::expected<std::optional<std::string>, std::string> {
    if (!session_.can_authenticate()) return std::unexpected("Wait until the agent is idle to sign in.");
    stop_transport();
    target_.generation = next_generation();
    start_transport();
    auto reopen = session_.reconnect_after_terminal_authentication();
    if (reopen) reset_after_open_ = reopen->empty();
    return reopen;
  });
  if (!reply) return std::unexpected(std::move(reply.error()));
  return std::move(*reply);
}

}  // namespace mitten
