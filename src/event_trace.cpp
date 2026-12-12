#include "event_trace.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <sys/acl.h>
#endif

#include <algorithm>
#include <cerrno>
#include <format>
#include <system_error>

#include "file_descriptor.hpp"

namespace mitten {

std::string_view diagnostic_rpc_method(std::string_view method) {
  static constexpr std::array<std::string_view, 20> methods{"initialize",
                                                            "authenticate",
                                                            "logout",
                                                            "session/new",
                                                            "session/load",
                                                            "session/resume",
                                                            "session/list",
                                                            "session/close",
                                                            "session/delete",
                                                            "session/set_title",
                                                            "session/prompt",
                                                            "session/cancel",
                                                            "session/set_config_option",
                                                            "session/set_mode",
                                                            "session/set_model",
                                                            "terminal/cancel",
                                                            "subagent/cancel",
                                                            "session/request_permission",
                                                            "elicitation/create",
                                                            "quota/status"};
  const auto found = std::ranges::find(methods, method);
  return found == methods.end() ? "other" : *found;
}

namespace {

std::string_view kind_name(EventTrace::Kind kind) {
  using Kind = EventTrace::Kind;
  switch (kind) {
    case Kind::ConnectionStarted: return "connection-started";
    case Kind::ConnectionEnded: return "connection-ended";
    case Kind::AgentStopped: return "agent-stopped";
    case Kind::AgentContinued: return "agent-continued";
    case Kind::RpcSent: return "rpc-sent";
    case Kind::RpcSendFailed: return "rpc-send-failed";
    case Kind::RpcResponse: return "rpc-response";
    case Kind::RpcError: return "rpc-error";
    case Kind::RpcTimeout: return "rpc-timeout";
    case Kind::AgentRequest: return "agent-request";
    case Kind::TurnCancelRequested: return "turn-cancel-requested";
    case Kind::CancelTimeout: return "cancel-timeout";
    case Kind::Dispatch: return "manager-dispatch";
    case Kind::BufferState: return "buffer-state";
    case Kind::SnapshotPublished: return "snapshot-published";
    case Kind::SnapshotApplied: return "snapshot-applied";
    case Kind::BufferSelected: return "buffer-selected";
  }
  return "unknown";
}

std::string file_error(std::string_view operation, int error) {
  return std::format("{}: {}", operation, std::generic_category().message(error));
}

struct TemporaryExport {
  std::string name;
  ~TemporaryExport() { if (!name.empty()) unlink(name.c_str()); }
};

bool owner_only(int fd) {
  struct stat info {};
  if (fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || info.st_uid != geteuid() || (info.st_mode & 0077)) {
    return false;
  }
#if defined(__APPLE__)
  auto acl = acl_get_fd_np(fd, ACL_TYPE_EXTENDED);
  if (!acl) return errno == ENOENT || errno == ENOTSUP;
  acl_entry_t entry;
  const bool has_entries = acl_get_entry(acl, ACL_FIRST_ENTRY, &entry) == 0;
  acl_free(acl);
  return !has_entries;
#else
  return true;
#endif
}

}  // namespace

void EventTrace::set_enabled(bool enabled) {
  const std::lock_guard lock(mutex_);
  enabled_.store(enabled, std::memory_order_relaxed);
}

void EventTrace::record(Kind kind, std::uint64_t buffer, std::uint64_t generation, std::uint64_t value,
                         std::string_view method) {
  if (!enabled()) return;
  const std::unique_lock lock(mutex_, std::try_to_lock);
  if (!lock) {
    dropped_.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  if (!enabled()) return;
  const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - started_);
  entries_[written_ % CAPACITY] = {written_ + 1, elapsed, kind, buffer, generation, value,
                                  method.empty() ? std::string_view{} : diagnostic_rpc_method(method)};
  ++written_;
}

EventTrace::Snapshot EventTrace::snapshot() const {
  const std::lock_guard lock(mutex_);
  const auto count = std::min<std::uint64_t>(written_, CAPACITY);
  const auto first = written_ - count;
  Snapshot result{.entries = {}, .overwritten = first, .dropped = dropped_.load(std::memory_order_relaxed),
                  .enabled = enabled()};
  result.entries.reserve(count);
  for (auto index = first; index < written_; ++index) result.entries.push_back(entries_[index % CAPACITY]);
  return result;
}

std::expected<void, std::string> export_event_trace(const std::filesystem::path& path, const EventTrace::Snapshot& trace) {
  if (!path.has_filename() || path.native().contains('\0')) return std::unexpected("Enter a valid trace file path.");
  auto name = (path.parent_path() / ".mitten-trace-XXXXXX").string();
  const FileDescriptor file(mkstemp(name.data()));
  if (file.get() < 0) return std::unexpected(file_error("Create trace file", errno));
  const TemporaryExport temporary{std::move(name)};
  if (fcntl(file.get(), F_SETFD, FD_CLOEXEC) < 0)
    return std::unexpected(file_error("Set trace file close-on-exec", errno));
  if (!owner_only(file.get())) return std::unexpected("Trace export needs an owner-only file without an extended ACL.");

  std::string data =
      std::format("mitten-event-trace-v1\nenabled\t{}\noverwritten\t{}\ndropped\t{}\n"
                  "sequence\telapsed_us\tevent\tbuffer\tconnection\tvalue\tmethod\n",
                  trace.enabled, trace.overwritten, trace.dropped);
  for (const auto& entry : trace.entries) {
    data += std::format("{}\t{}\t{}\t{}\t{}\t{}\t{}\n", entry.sequence, entry.elapsed.count(),
                        kind_name(entry.kind), entry.buffer, entry.generation, entry.value, entry.method);
  }
  for (std::string_view remaining(data); !remaining.empty();) {
    const auto written = write(file.get(), remaining.data(), remaining.size());
    if (written == -1 && errno == EINTR) continue;
    if (written <= 0) return std::unexpected(file_error("Write trace file", written == 0 ? EIO : errno));
    remaining.remove_prefix(static_cast<std::size_t>(written));
  }
  if (fsync(file.get()) != 0) return std::unexpected(file_error("Sync trace file", errno));
  if (link(temporary.name.c_str(), path.c_str()) != 0) {
    const auto error = errno;
    if (error == EEXIST) return std::unexpected("A file already exists at the trace export path.");
    return std::unexpected(file_error("Publish trace file", error));
  }
  return {};
}

}  // namespace mitten
