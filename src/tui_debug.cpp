#include "tui_app.hpp"

#include <sys/resource.h>

#include <format>
#include <ranges>

#include "build_info.hpp"

namespace mitten::tui {
namespace {

std::string_view state_name(State state) {
  switch (state) {
    case State::Starting: return "Starting";
    case State::ReviewingRoots: return "Reviewing workspace roots";
    case State::CreatingSession: return "Creating session";
    case State::LoadingSession: return "Loading session";
    case State::ClosingSession: return "Closing session";
    case State::DeletingSession: return "Deleting session";
    case State::Closed: return "Closed";
    case State::SettingConfig: return "Setting configuration";
    case State::AuthenticationRequired: return "Authentication required";
    case State::Authenticating: return "Authenticating";
    case State::LoggingOut: return "Logging out";
    case State::Ready: return "Ready";
    case State::Running: return "Running";
    case State::Cancelling: return "Cancelling";
    case State::Failed: return "Failed";
  }
  return "Unknown";
}

std::string_view failure_name(SessionManager::DebugSnapshot::Failure failure) {
  using Failure = SessionManager::DebugSnapshot::Failure;
  switch (failure) {
    case Failure::None: return "None";
    case Failure::Transport: return "Transport";
    case Failure::Protocol: return "Protocol";
    case Failure::Timeout: return "Timeout";
    case Failure::Setup: return "Session setup";
  }
  return "Unknown";
}

std::string_view detail_name(TranscriptDetailLevel level) {
  switch (level) {
    case TranscriptDetailLevel::Collapsed: return "collapsed";
    case TranscriptDetailLevel::Compact: return "compact";
    case TranscriptDetailLevel::Expanded: return "expanded";
  }
  return "unknown";
}

std::optional<long> peak_rss_kib() {
  struct rusage usage {};
  if (getrusage(RUSAGE_SELF, &usage) != 0) return {};
#if defined(__APPLE__)
  return usage.ru_maxrss / 1024;
#else
  return usage.ru_maxrss;
#endif
}

}  // namespace

void Tui::show_debug_info() {
  const auto& view = active_view();
  const auto& transcript = view.transcript;
  const auto* interaction = interaction_view();
  const auto action = active_session().permission()                         ? "Permission"
                      : interaction && interaction->url()                    ? "URL elicitation"
                      : interaction && interaction->question()               ? "Form elicitation"
                      : interaction && interaction->auth_review              ? "Terminal sign-in review"
                      : transcript.searching()                               ? "Transcript search"
                      : view.prompt_history.searching()                      ? "Prompt history search"
                                                                            : "None";
  const auto uptime =
      std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started_at_).count();
  std::string ui;
  for (const auto part : build_info() | std::views::split('\n')) {
    const std::string_view line(part);
    if (line.starts_with("Version") || line.starts_with("Commit") || line.starts_with("Compiler")) {
      ui.append(line);
      ui += '\n';
    }
  }
  const auto rss = peak_rss_kib();
  ui += std::format("TUI uptime  {} s\nPeak RSS  {}\n\n"
                    "Active buffer  {}\nInteraction  {}\n"
                    "Transcript  {} entries, {} cached rows\n"
                    "Viewport  top row {}, {} rows, {}\n"
                    "Details  {}\nLayout  {}",
                    uptime, rss ? std::format("{} KiB", *rss) : "unavailable", active_handle_, action,
                    transcript.content().entries().size(), transcript.cached_row_count(),
                    transcript.rendered_top_row(), transcript.viewport_height(),
                    transcript.following() ? "following" : "scrolled", detail_name(transcript.detail_level()),
                    transcript.layout_pending() ? "pending" : "cached");
  ++debug_request_;
  const bool queued = manager_.request_debug_snapshot(active_handle_, debug_request_);
  help_view_ = HelpView{.debug = HelpView::DebugView{debug_request_, queued, std::move(ui)}};
}

void Tui::append_debug_rows(std::vector<Row>& rows, int width) {
  auto& view = *help_view_->debug;
  if (auto snapshot = manager_.take_debug_snapshot(); snapshot && snapshot->request == view.request)
    view.snapshot = std::move(snapshot);
  wrap(rows, "Debug snapshot", width, StyleRole::Heading);
  wrap(rows, view.ui, width);
  rows.emplace_back();
  wrap(rows, "Session manager", width, StyleRole::Heading);
  if (!view.snapshot) {
    wrap(rows, view.queued ? "Manager state unavailable · collection pending" : "Manager state unavailable · try again",
         width, StyleRole::Secondary);
    return;
  }
  const auto& snapshot = *view.snapshot;
  wrap(rows, std::format("Buffers  {}    Connections  {}    Collection delay  {} ms", snapshot.buffer_count,
                         snapshot.connection_count, snapshot.collection_delay.count()), width);
  if (const auto& queues = snapshot.manager_queues) {
    wrap(rows, std::format("Queued  {} operations, {} transport notifications", queues->operations,
                           queues->transport_notifications), width);
  } else {
    wrap(rows, "Manager queues unavailable", width, StyleRole::Secondary);
  }
  for (const auto& buffer : snapshot.buffers) {
    wrap(rows, std::format("Buffer {} · connection {} · {}{}", buffer.target.handle, buffer.target.generation,
                           state_name(buffer.state), buffer.catalog ? " · catalog" : ""), width);
  }
  if (snapshot.buffer_count > snapshot.buffers.size())
    wrap(rows, std::format("{} more buffers", snapshot.buffer_count - snapshot.buffers.size()), width,
         StyleRole::Secondary);
  rows.emplace_back();
  wrap(rows, "Active connection", width, StyleRole::Heading);
  if (!snapshot.active_connection) {
    wrap(rows, "Active connection unavailable", width, StyleRole::Secondary);
    return;
  }
  const auto& connection = *snapshot.active_connection;
  const auto state = !connection.active ? "inactive" : connection.agent_stopped ? "stopped" : "active";
  wrap(rows, std::format("Connection {} · ACP v{} · {}{}{}", connection.generation, connection.protocol_version, state,
                         connection.changing ? " · changing" : "",
                         connection.cancel_timed_out ? " · cancellation timed out" : ""), width);
  wrap(rows, std::format("Last connection failure  {}", failure_name(connection.failure)), width);
  wrap(rows, std::format("Pending  {} outgoing RPCs, {} incoming requests, {} queued opens",
                         connection.requests.count, connection.incoming_requests, connection.queued_opens), width);
  for (std::size_t index = 0; index < std::min(connection.requests.count, connection.requests.oldest.size()); ++index) {
    const auto& request = connection.requests.oldest[index];
    wrap(rows, std::format("RPC {} · {} · {} ms", request.id, request.method, request.age.count()), width);
  }
  if (const auto& queues = connection.queues) {
    wrap(rows, std::format("Child PID  {}",
                           queues->child_pid > 0 ? std::to_string(queues->child_pid) : "unavailable"), width);
    wrap(rows, std::format("Transport send  {} frames, {} bytes\nTransport receive  {} frames, {} bytes",
                           queues->send_frames, queues->send_bytes, queues->receive_frames, queues->receive_bytes), width);
  } else {
    wrap(rows, "Transport queues and child PID unavailable", width, StyleRole::Secondary);
  }
}

void Tui::set_event_trace_enabled(bool enabled) {
  manager_.event_trace().set_enabled(enabled);
  binding_notice_ = enabled ? "Event tracing enabled" : "Event tracing stopped";
}

void Tui::dump_event_trace(std::string_view path) {
  if (path.empty() || path.contains('\0')) {
    binding_notice_ = "Enter a trace file path, for example M-x dump-event-trace trace.tsv";
    return;
  }
  if (event_trace_export_pending_) {
    binding_notice_ = "An event trace export is already running";
    return;
  }
  const auto destination = std::filesystem::path(active_session().cwd()) / std::filesystem::path(path);
  auto snapshot = manager_.event_trace().snapshot();
  event_trace_export_pending_ = true;
  binding_notice_ = "Exporting event trace";
  event_trace_export_worker_ = std::jthread([this, destination, snapshot = std::move(snapshot)] {
    auto result = export_event_trace(destination, snapshot);
    {
      const std::lock_guard lock(event_trace_export_mutex_);
      event_trace_export_result_ = result ? std::string("Event trace exported") : std::move(result.error());
    }
    wake_ui();
  });
}

void Tui::poll_event_trace_export() {
  if (!event_trace_export_pending_) return;
  const std::lock_guard lock(event_trace_export_mutex_);
  if (!event_trace_export_result_) return;
  binding_notice_ = std::move(*event_trace_export_result_);
  event_trace_export_result_.reset();
  event_trace_export_pending_ = false;
}

}  // namespace mitten::tui
