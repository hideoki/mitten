# Diagnostics

This reference owns debug snapshots, the internal event trace, and the
protocol log format. See [resource limits](specification.md#timeouts-and-resource-limits)
for sizes and [usage](../user/usage.md#check-the-build-and-protocol-log)
for commands and safe handling.

## Diagnostic snapshots and events

`M-x debug-info` captures transcript layout counters on the UI thread and
queues one collection on the manager executor. The manager publishes the
result as a value with a request identifier and a collection delay. It
includes totals, up to eight buffer summaries, and up to four pending RPCs
for the active connection. Transport queue counts and the child PID are
copied under a try-lock. A busy lock means those fields are unavailable.
The manager takes a separate sample from the UI, so the results can represent
slightly different instants. The view uses fixed state and failure categories
plus locally generated numeric IDs.

The opt-in internal event trace records manager dispatch, agent connection
lifecycle, RPC send and response correlation, timeouts, buffer selection,
and meaningful snapshot transitions. Publication and consumption events
carry the snapshot revision. Rendering and individual transcript chunks
produce no entries on their own. The manager and UI make a single try-lock
attempt per event. The fixed ring retains 512 entries, counting overwritten
entries and events dropped due to contention separately.

An explicit export copies the latest trace and sends it to a file worker.
The versioned TSV uses a monotonic sequence and elapsed microseconds. The
`value` column carries a local RPC ID for outbound RPCs, a revision for
snapshot events, a `Session::State` ordinal for buffer-state events, a failure
category for connection-end events (0 orderly, 1 transport, 2 protocol,
3 timeout, 4 setup), or the stop signal for agent-stop events. Zero in the
buffer or connection column means the event has no identifier of that kind.
Unknown RPC methods are recorded as `other`. Agent-assigned IDs, paths,
arguments, prompt and tool text, and protocol payloads are excluded.

## Protocol log

`--protocol-log=FILE` appends a JSON object for each newline-terminated
frame. The worker samples the wall clock when it finishes writing a send
or assembling a receive. It serializes complete records before acquiring
the shared write mutex, so file order can differ from timestamp order
across connections. A generation is unique only within one Mitten process;
appending traffic from another launch can reuse the same generation. Use
separate log files when comparing runs.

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

[Event trace](../../src/event_trace.cpp) ·
[Manager collection and publication](../../src/session_manager.cpp) ·
[Debug views](../../src/tui_debug.cpp) ·
[Protocol log and transport tests](../../tests/stdio_transport_test.cpp) ·
[PTY registrations](../../tests/CMakeLists.txt)

Protocol logs include raw agent content and may contain secrets. Internal
snapshots and trace exports exclude raw ACP payloads; they are not a
substitute for the protocol log when inspecting wire behavior.
