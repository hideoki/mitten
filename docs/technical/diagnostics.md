# Diagnostics

This reference describes debug snapshots, the internal event trace, and the
protocol log format. See the [usage guide](../user/usage.md#check-the-build-and-protocol-log)
for collection and handling instructions.

## Diagnostic snapshots and events

`M-x debug-info` captures transcript layout counters on the UI thread and
requests one collection on the manager executor. The request can be declined
if the command queue lock is busy, the manager is shutting down, or another
collection is pending. The manager publishes a result with the request ID and
collection delay. It includes totals, up to eight buffer summaries, and up to
four pending RPC summaries for the active connection. The manager samples its
own queue counts and the transport queue counts and child PID under separate
try-locks. If a lock is busy, the fields from that sample are unavailable.
The UI and manager samples can represent different instants. The view uses
fixed state and failure categories and locally generated numeric IDs.

The opt-in internal event trace records manager dispatch, agent connection
lifecycle, RPC send and response correlation, timeouts, buffer selection,
and meaningful snapshot transitions. Publication and consumption events
carry the snapshot revision. Rendering and individual transcript chunks
produce no entries on their own. The manager and UI make a single try-lock
attempt per event. The fixed ring retains 512 entries, counting overwritten
entries and events dropped due to contention separately.

An explicit export copies the latest trace and sends it to a file worker.
The worker creates a new owner-only file and rejects an existing destination.
The `mitten-event-trace-v1` TSV uses a monotonic sequence and elapsed
microseconds. Its `value` column carries a local RPC ID for outbound RPCs,
a revision for snapshot events, an `acp::SessionState` ordinal for buffer-state
events, a failure category for connection-end events (0 orderly, 1 transport,
2 protocol, 3 timeout, 4 setup), or the stop signal for agent-stop events.
Zero in the buffer or connection column means the event has no identifier
of that kind.
Unknown RPC methods are recorded as `other`. Agent-assigned IDs, paths,
arguments, prompt and tool text, and protocol payloads are excluded.

## Protocol log

`--protocol-log=FILE` records raw ACP frames, which may contain secrets.
Mitten opens the file before spawning the child. It requires a regular file
owned by the current effective user, with owner-only permissions and, on
macOS, no extended ACL. See the [usage guide](../user/usage.md#check-the-build-and-protocol-log)
for file setup and retention.

The transport worker appends a JSON Lines record after it finishes writing
an outbound frame or assembling a newline-terminated inbound frame within
the [size limit](specification.md#timeouts-and-resource-limits). It skips
partial outbound writes and an unterminated tail at EOF. It samples the wall
clock and serializes the record before taking the process-wide log mutex, so
file order can differ from timestamp order across connections. Each generation
identifies one child lifetime within one Mitten launch. Use separate log files
to distinguish generations across launches.

| Field | Value |
| --- | --- |
| `timestamp` | UTC ISO 8601 string with six fractional digits, for example `2026-11-28T01:00:00.123456Z`. |
| `generation` | Numeric connection generation assigned by the manager. |
| `direction` | `send` for client-to-agent and `recv` for agent-to-client. |
| `message` | The frame as a nested JSON value, with whitespace outside strings removed and all fields kept. Invalid JSON, including an empty frame, is saved as an escaped string. If the frame contains invalid UTF-8, each non-ASCII byte is encoded as `\u00xx`. |

```sh
jq -c 'select(.direction == "recv" and .generation == 1 and .message.method? == "session/update") | .message' acp.jsonl
```

[User guidance on log files](../user/usage.md#check-the-build-and-protocol-log) ·
[Transport implementation](../../src/stdio_transport.cpp)

## Verification

[Event trace](../../src/event_trace.cpp) · [Trace tests](../../tests/event_trace_test.cpp) ·
[Manager collection and publication](../../src/session_manager_publication.cpp) ·
[Debug views](../../src/tui_debug.cpp) ·
[Protocol log and transport tests](../../tests/stdio_transport_test.cpp) ·
[Diagnostics PTY tests](../../tests/tui_keybindings_test.py)
