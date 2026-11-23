# Design

Mitten runs a session manager independently of the terminal. Each conversation
has a local handle and a working directory. The TUI can display any open
buffer while the manager continues processing output and questions for other
buffers. The selected preset normally uses one shared agent process.
A preset can use a dedicated process per session when its agent requires it.

## Components

| Component | Responsibility |
| --- | --- |
| `stdio_transport` | Spawn and reap a child, frame messages by newline, and exchange queued input and output on a worker thread. |
| `agent_connection` | Own the transport, negotiate a protocol version, decode envelopes, cache capabilities, and correlate replies with outbound RPCs. |
| `session_manager` | Own connections and session handles. Serialize commands, route frames, stage opens, and publish state and transcript changes. |
| `session_manager_lifecycle` | Manage close, detach, reopen, catalog lifetimes, restart, and sign-in reconnect. |
| `acp_v1`, `acp_v2` | Apply protocol operations to each session. Store effective settings, transcript content, activity, usage, questions, and prompt delivery state. |
| `transcript_content` | Merge message chunks, activity updates, notices, and compaction summaries without a terminal dependency. |
| `tui`, `tui_sessions` | Select a buffer, display open buffers, and manage drafts, attachments, and questions by handle. |
| `tui_catalog` | Query, navigate, and display the saved session catalog. |
| `tui_render`, `tui_transcript` | Wrap transcript rows and render the conversation, menus, and status. |
| `tui_auth`, `tui_links`, `tui_commands` | Handle sign-in review, pager and editor handoff, and local commands. |
| `agent_config` | Resolve the agent command, environment, connection mode, and session options from the startup preset. |

`mitten_core` contains the manager, session handlers, transport, and transcript
model. It has no dependency on FTXUI. Tests can inspect a session's transcript
and answer a question without a view.

## Execution and routing

The manager executor alternates targeted commands with bounded batches of
transport frames. Each batch preserves wire order. It applies all complete
frames before publishing an EOF or child exit. Transport errors include the
connection generation and, for a started child, the exit status and up to
the final 4 KiB of stderr. The transport rejects new writes after a pipe
failure and briefly drains any remaining output.

Each child has a generation. Its outbound RPC table records the owner and
method before a reply can be applied. Its inbound request table maps an
agent request ID to the owner that can answer it. The tables are independent
and preserve the type of each ID. Session notifications use the remote ID
within that generation. A request-scoped elicitation uses the parent outbound
RPC to find its owner. The manager verifies the generation and question token
when the user responds.

The manager publishes immutable session snapshots with revisions and ordered
transcript changes. The UI can pause repaint notifications during terminal
handoff and then receive the latest state and accumulated changes. Buffer
selection changes only the view. Each view retains its draft, attachments,
cursor, transcript position, and unsubmitted answers. Delayed editor work
targets the handle that launched it.

The transport limits each frame to 8 MiB and bounds its pending queues.
With `--protocol-log`, it serializes complete records across transport
workers. Each record starts with the connection generation in brackets,
followed by the direction and raw JSON.

## Opening and closing

New and reopened conversations use the same manager path as startup. The
manager reserves a local handle before sending an open request. It serializes
open requests on each connection and continues routing live events to sessions
that are already attached. An open transaction can stage up to 65,536 updates
and 64 MiB of session IDs and update payloads. Only the matching session's
events are applied after a successful open. On failure, the pending history
is discarded and the other buffers retain their state.

ACP v1 prefers `session/load` and can fall back to negotiated
`session/resume`. ACP v1 resume retains the in-memory transcript when
reopening a disconnected buffer. ACP v2 requests full replay and adopts the
foreground snapshot that follows `replay_complete`. In ACP v2 a prompt
response acknowledges insertion. Foreground updates determine when work ends.

The saved catalog runs on the invoking connection when possible. It can use
a temporary child when no live buffer is available. Selecting an already
open entry focuses its buffer. A delayed load can complete after the user
switches away, in which case its result remains available in the buffer list.

Closing an idle buffer sends `session/close` if supported and waits for the
agent's result. On agents without remote close, Mitten detaches the local
buffer and discards further notification traffic for that remote ID in the
same generation. A dedicated child is reaped when its buffer closes.
Deleting a saved entry is a separate catalog operation.

## Connection recovery

Restart, terminal sign-in reconnect, and logout check for active work and
questions on the affected connection. Restart reloads a named preset or
reuses the original explicit arguments. A new child receives a fresh
generation. A plain restart reopens the invoking session and leaves its
previous connection's other buffers readable and disconnected. Manual
reopen retains the local handle and replaces the transcript only after a
successful replay. An agent that resumes without replay can continue from
the local transcript.

On disconnect, pending prompts with uncertain delivery stay with their
buffer. The user can retry explicitly after reopening the original session.
Mitten sends the original blocks and reuses the idempotency key in ACP v2.
On quit, Mitten detaches the UI subscriber, stops admitting commands, drains
the children, and joins its workers.

See the [multi-session design](multi-session-design.md) for the routing and
lifecycle requirements and [Usage](usage.md) for the commands and settings.
