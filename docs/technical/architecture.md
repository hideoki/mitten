# Mitten architecture

Mitten is a terminal client for the Agent Client Protocol (ACP). It runs
agents as child processes over stdio and presents each conversation in a
local buffer. An agent can continue working while the user views another
buffer or gives the foreground terminal to an editor.

The [technical specification](specification.md) defines client behavior
and limits. The [session lifecycle](session-lifecycle.md) covers the
implementation of session state, routing, replay, and recovery.

## Components and ownership

```mermaid
flowchart TB
    UI["Tui · main thread"]
    M["SessionManager · executor"]
    S["Session · per buffer"]
    C["AgentConnection · per generation"]
    T["StdioTransport · per-connection worker"]
    A["ACP agent · child process"]

    UI <-->|"Commands, snapshots, events"| M
    M -->|"Route by owner"| S
    S -->|"Send ACP messages"| C
    M -->|"Drain and decode"| C
    C <-->|"Complete JSON-RPC frames"| T
    T -.->|"Wake by generation"| M
    T <-->|"Stdio pipes"| A
```

| Component | Responsibility |
| --- | --- |
| Startup and configuration | CLI parsing, foreground-terminal checks, application settings, and resolution of an agent preset or explicit argument vector. See [main.cpp](../../src/main.cpp) and [agent_config.cpp](../../src/agent_config.cpp). |
| `Tui` and `BufferView` | Active buffer, drafts, attachments, prompt history, form input, transcript layout, and terminal handoff. See [tui_app.hpp](../../src/tui_app.hpp) and [tui.cpp](../../src/tui.cpp). |
| `SessionManager` | Local handles, connection generations, saved-session reservations, message routing, deadlines, and publications for the TUI. See [session_manager.hpp](../../src/session_manager.hpp) and [session_manager.cpp](../../src/session_manager.cpp). |
| `acp_v1::Session` | Session state for both ACP versions, including effective settings, turns, replay, interactions, and uncertain submissions. See [acp_v1.hpp](../../src/acp_v1.hpp) and [acp_v2.cpp](../../src/acp_v2.cpp). |
| `AgentConnection` and `rpc` | Connection-level negotiation and capabilities, JSON-RPC envelopes, and pending outbound calls with their owners, methods, and deadlines. See [agent_connection.hpp](../../src/agent_connection.hpp) and [json_rpc.hpp](../../src/json_rpc.hpp). |
| `StdioTransport` | Child process, pipe I/O, frame assembly, queue limits, and diagnostics. Its interface carries strings and status. See [stdio_transport.hpp](../../src/stdio_transport.hpp) and [stdio_transport.cpp](../../src/stdio_transport.cpp). |

The C++23 `mitten_core` library contains the application logic below the
TUI, including the terminal-independent transcript model. It uses Glaze
for JSON and YAML and the platform threads library for concurrency.
The executable adds FTXUI for terminal input and rendering and CLI20 for
command-line parsing. Process and terminal management use POSIX APIs.
Tests use GoogleTest and Python PTY fixtures. [Build targets](../../CMakeLists.txt),
[Test registration](../../tests/CMakeLists.txt).

## Threads and synchronization

| Execution context | Mutable state and work |
| --- | --- |
| Main thread | Runs the FTXUI event loop. Owns terminal input, event dispatch, all buffer views, layout, and rendering. |
| Manager executor | Owns sessions, connection records, routing tables, open reservations, and protocol deadlines. A condition variable wakes it for a queued command, transport wake, deadline, or shutdown. |
| One stdio worker per live connection | Owns the child and its pipe descriptors. It polls stdin, stdout, and stderr, assembles frames, and offers completed frames to the executor. |
| UI timer | Posts ticks for visible activity and elapsed time, and wakes the UI when a prefix hint becomes due. The UI decides what to draw. |
| File search and Git status workers | Read workspace paths and Git metadata. Results carry revisions so the UI receives only results for its current request. |
| Prompt archive worker | Runs archive reads, writes, and clears in queue order. The UI owns each buffer's in-memory history and applies archive replies by operation ID. |
| External command and export workers | Write selected text to the clipboard command, reap background openers, and export a copy of the event trace. The UI applies completion results and shows failures. |

The transport queues protect frames, queue accounting, and process status.
The worker releases the transport mutex before waking the manager. The
manager releases its queue mutex before draining a transport or running
a command. The executor drains up to 64 frames from one generation per
normal iteration and then runs a waiting command. Before expiring a
deadline, it drains frames already queued for that generation. The
publication mutex protects snapshots, unread events, and the subscriber.
The subscriber runs under that lock and only posts a UI event. Protocol
log writes use a separate mutex across transport workers.
[Executor and publications](../../src/session_manager.cpp),
[Transport queues](../../src/stdio_transport.cpp),
[Status helpers](../../src/tui.cpp) and [working_directory.cpp](../../src/working_directory.cpp).

### Diagnostic snapshots and events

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

### Blocking operations

Agent replies arrive asynchronously, including while a different buffer
is visible. Most TUI commands still wait on a future for the executor to
finish the local operation. The wait can include protocol encoding, file
mention resolution, or joining a transport worker during replacement or
cleanup. While the executor joins a worker, every connection waits for
its next dispatch. Attachment reads and workspace path validation still
run on the UI thread. A worker indexes workspace paths and completes
explicit paths for the file picker. Changing the roots, closing the picker,
or switching buffers cancels its index scan. Archive operations, clipboard
writes, and trace exports run on workers. Editor, pager, terminal sign-in,
and foreground opener commands pause the UI event loop. The executor and
stdio workers continue processing eligible work during those handoffs.
[Command dispatch](../../src/session_manager.hpp),
[Prompt preparation](../../src/acp_v1_turn.cpp),
[File operations](../../src/prompt_attachment.cpp),
[Workspace file search](../../src/workspace_file_search.cpp),
[Prompt archive](../../src/prompt_archive.cpp),
[Terminal handoff](../../src/tui.cpp).

## Sessions, connections, and buffers

An **agent identity** is the preset name or the explicit argument vector.
A **connection generation** identifies one lifetime of a child and its ACP
connection. A **remote session ID** identifies an agent conversation.
A **local handle** identifies the buffer through a reopen or connection
replacement. The manager's buffer record holds a `Session` and shares
ownership of its connection record. The buffer's command target pairs
its handle with the generation and changes when it is rebound. The
corresponding TUI buffer holds the draft and transcript view. A disconnected
buffer can keep its session ID and history after the manager retires the
transport.
[Manager records](../../src/session_manager.hpp),
[Buffer lifecycle](../../src/session_manager_lifecycle.cpp).

Several buffer records can share one connection in `shared` mode.
`per-session` gives each buffer a dedicated child. A catalog can use a
connection without attaching a conversation.
[Connection modes](session-lifecycle.md#buffers-and-connections) ·
[Catalog lifecycle](session-lifecycle.md#browse-or-close-sessions)

### Startup and session opening

```mermaid
sequenceDiagram
    participant U as Main and TUI
    participant M as Manager
    participant T as Worker
    participant A as Agent

    U->>M: Reserve buffer and start
    M->>T: Start and queue initialize
    T->>A: Spawn and send initialize
    A-->>T: Version and capabilities
    T-->>M: Wake for reply
    M->>T: Queue session setup
    T->>A: New, load, or resume
    A-->>T: Updates and result
    T-->>M: Wake for frames
    M-->>U: Publish state and events
```

`main` passes the resolved command, settings, startup directory, and
optional saved-session ID to the TUI. The manager uses the same open
mechanism for startup and later requests, including opens from the
catalog. The manager reserves the saved identity and the opening slot.
The session stages updates and commits them after validating the reply
and required replay. The TUI can apply the result without changing focus
if the user has since navigated elsewhere.
[Startup](../../src/main.cpp) ·
[Open and replay](session-lifecycle.md#open-and-restore-a-buffer) ·
[Selection and focus](../../src/tui_sessions.cpp)

### State transitions

```mermaid
stateDiagram-v2
    [*] --> Starting
    Starting --> Opening: Initialized
    Opening --> Ready: Attached
    Ready --> Running: Submit
    Running --> Ready: Settled
    Running --> Cancelling: Cancel
    Cancelling --> Ready: Settled
```

The diagram follows a successful open and a turn. `Opening` represents
`CreatingSession` or `LoadingSession`. See the
[state table](session-lifecycle.md#session-states-and-transitions) for
authentication, replay, cancellation, and failure paths. The
[lifecycle operations](session-lifecycle.md#replace-or-recover-a-connection)
describe which buffers remain bound when a child is replaced.

## Protocol and transport

`StdioTransport` adds newline delimiters to outbound messages and
assembles complete inbound frames. It uses separate pipes for protocol
stdout and diagnostic stderr, bounds pending writes, and pauses stdout
reads when the receive queue fills. After a write failure it stops accepting
sends and allows remaining output to arrive for a limited period. The
disconnect diagnostic can include the child's exit status and up to 4 KiB
of its final stderr. Optional protocol logging records completed sends and
receives as JSON Lines.
[Stdio transport](../../src/stdio_transport.cpp).

The worker spawns the agent with its argument vector and environment
overrides, in a separate POSIX session with no controlling terminal.
Session setup passes each buffer's working directory in ACP messages.
The Mitten process keeps its startup directory. The transport observes
stop and continue separately from exit. During cleanup it closes the
protocol pipes and continues to drain stderr as it waits. It sends TERM
to the process group, sends CONT if TERM succeeds, and sends KILL before
reaping the leader. On quit, the TUI detaches the subscriber and
requests cancellation where available. Manager shutdown stops admitting
commands, finishes queued commands, and joins its executor after it
stops and joins the workers.
[Child lifetime](../../src/stdio_transport.cpp),
[Spawn arguments](../../src/process_spawn.hpp),
[Shutdown](../../src/tui.cpp) and [session_manager.cpp](../../src/session_manager.cpp).

`AgentConnection` handles envelope decoding, negotiation, and outbound
request tracking. `SessionManager` owns the routing indexes for each
connection. The indexes record which IDs each buffer owns so the manager
can remove old routes when a session changes. `Session` applies the
incoming messages using the semantics of the negotiated protocol.
[Envelope validation](../../src/agent_connection.cpp) ·
[Routing table](session-lifecycle.md#route-wire-messages) ·
[Protocol support](specification.md#acp-support)

### Protocol log

`--protocol-log=FILE` appends a JSON object for each newline-terminated
frame. The worker samples the wall clock when it finishes writing a send
or assembling a receive. It serializes complete records before acquiring
the shared write mutex, so file order can differ from timestamp order
across connections.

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

### Prompt and interaction flow

```mermaid
sequenceDiagram
    participant U as TUI
    participant M as Manager and Session
    participant A as Agent over stdio

    U->>M: Submit draft with buffer target
    M->>A: session/prompt
    M-->>U: Local acceptance
    loop Streaming
        A-->>M: Session updates
        M-->>U: Publish state and events
    end
    opt Agent needs user input
        A->>M: Permission request or elicitation
        M-->>U: Publish pending interaction
        U->>M: Answer with target and sequence
        M-->>A: Reply on inbound RPC ID
    end
    A-->>M: V1 result or V2 foreground update
    M-->>U: Publish resulting turn state
```

The diagram shows one ordering. V2 insertion acknowledgements and
session updates can interleave. The TUI clears a draft after local
acceptance, and the session retains the submitted content while delivery
is unsettled. Permissions and elicitations can arrive during setup as
well as a turn. Request-scoped elicitations can also belong to catalog
operations. The session validates request scope and form values. The
TUI obtains consent before launching a browser, and a detached waiter
reaps the launcher without holding the terminal. The manager routes
withdrawals by inbound request ID and URL completions by the accepted
elicitation ID.
[Prompt and interaction state](../../src/acp_v1_turn.cpp),
[URL review](../../src/tui_form.cpp), [Catalog interactions](../../src/tui_catalog.cpp).

## TUI architecture

- **Commands.** The TUI calls named `SessionManager` operations with a
  buffer target. The executor checks the target and any in-progress
  connection transition before invoking the session. It then updates
  routes and publishes the updated buffer state. Callers receive
  a single result for dispatch and the requested operation.
  [Manager API](../../src/session_manager.hpp),
  [Command completion](../../src/session_manager.cpp).
- **Publication.** The executor publishes immutable, revisioned
  `SessionSnapshot` values alongside ordered transcript events and
  one-shot results. Publications are per buffer. Repaint notifications
  can coalesce, while unread events accumulate until the UI consumes
  them. A transcript reset supersedes earlier unread events for that
  buffer. Catalog and other result slots hold the latest unread value.
  [Snapshot and publication types](../../src/session_manager.hpp),
  [Publication store](../../src/session_manager.cpp).
- **Input.** The event handler applies pending publications before
  processing a key. It discards a key meant for an interaction that was
  replaced in the meantime. Context routes keys to the buffer switcher,
  dialogs, command palette, transcript controls, or text entry.
  Configurable bindings map keys and chords to actions. The default
  `C-x` prefix groups buffer, session lifecycle, and view shortcuts.
  `C-c` groups agent settings and turn cancellation. The delayed prefix
  overlay uses the same availability checks as dispatch. `C-g` or Escape
  clears a pending prefix.
  Activity and timer ticks redraw only the changed rows or cells outside
  the overlay, with the input cursor preserved.
  [Dispatch](../../src/tui_input.cpp), [Keybinding loader](../../src/keybindings.cpp),
  [Default bindings](../user/keybindings.md).
- **Drafts.** The TUI prompt input holds the active draft and cursor.
  Buffer switches save them in the outgoing view and restore them from
  the incoming view. Closing a buffer or applying an editor result
  resolves the draft by its owning handle.
  [Buffer selection](../../src/tui_sessions.cpp) ·
  [Editor results](../../src/tui_commands.cpp)
- **Rendering and transcript.** The renderer combines the active snapshot
  with local view state. The session publishes ordered events and the TUI
  keeps the transcript for each buffer. `TranscriptContent` merges message
  chunks and updates activities by identity. The TUI transcript owns cached
  rows, detail expansion, scroll position, search, and link discovery.
  The agent reply layout reuses stable rows and reflows the tail as Markdown
  arrives.
  Inactive views keep consuming their own events. Each session records its
  monotonic start and end timestamps at prompt dispatch and settlement.
  The renderer reads those timestamps from the active snapshot and
  samples elapsed time independently of session publications.
  [Rendering](../../src/tui_render.cpp), [Prompt area](../../src/tui_prompt.cpp),
  [Transcript model](../../src/transcript_content.cpp),
  [Transcript view](../../src/tui_transcript.cpp),
  [Markdown layout](../../src/tui_markdown.cpp).
- **Terminal styles.** Transcript rows cache semantic roles alongside text
  and layout metadata. Row rendering applies those roles and overlays for
  selection and search matches. The style mapping resolves terminal colors
  and attributes at draw time, so the same cached rows serve each color
  depth. The prompt marker, separator activity, session status, prefix hints,
  and menus also use the shared mapping.
  [Row rendering](../../src/tui_rows.cpp), [Style mapping](../../src/tui_style.cpp).
- **External commands.** The TUI unsubscribes and restores terminal I/O
  before invoking an editor, pager, foreground opener, or reviewed terminal
  sign-in command in the foreground process group. Prompt editing captures a TUI
  frame before the handoff and paints it in the alternate screen with
  ordinary input modes. It batches the screen switch and frame with
  synchronized output when the terminal supports it. Terminal editors
  can redraw and change modes. Mitten restores the saved terminal settings
  when the editor exits and restores the screen on handled job-control and
  termination signals. It resubscribes and reads accumulated
  publications when the command returns. The editor and pager use the
  invoking buffer's directory. An editor result applies only to the
  originating buffer and edit operation if its draft still matches.
  [Terminal handoff](../../src/tui.cpp),
  [Interactive process](../../src/interactive_command.cpp),
  [Editor](../../src/tui_commands.cpp) and [pager](../../src/tui_links.cpp),
  [External command settings](../user/configuration.md#external-commands).

## Architectural invariants

| Invariant | Why it matters |
| --- | --- |
| Keep wire framing and child I/O in the transport, routing in the manager and connection, ACP semantics in the session, and presentation in the TUI. | Protocol work must continue while the TUI is paused, and rendering must be independent of pipe readiness. |
| The executor is the sole writer of live session, connection, and route state. The UI owns its views and consumes immutable snapshots. Transport callbacks post wakes after releasing the transport lock. The subscriber only posts a UI event. | This keeps mutations ordered, avoids lock cycles, and lets UI rendering use a stable view. |
| Keep a session's connection record alive for the lifetime of its binding. Retiring a generation stops and joins its transport before the manager releases the record. Ignore wakes and commands for replaced generations. | A session keeps a reference to its protocol connection. Late work must never reach a replacement child or a different buffer. |
| Scope wire IDs to the connection, preserve their JSON types, and keep inbound and outbound ID tables separate. Validate the handle, generation, and interaction sequence when answering. | Different sessions, peers, and replacement children can reuse IDs. A delayed key press must answer only the interaction that was shown. |
| Reserve one open at a time per connection and commit staged history only after the matching open succeeds. Keep detached IDs out of unrelated opens. | Early or late replay must not overwrite another conversation or erase readable history after a rejected load. |
| Process frames in order within each connection and drain queued frames before handling disconnect or expiring a request. Keep unread events until consumed unless the transcript resets. | A final reply can settle delivery or cancellation before failure is reported. A coalesced repaint must carry all applicable transcript changes. |
| Keep drafts, view state, transcript, and relative paths scoped to the owning buffer. Check connection-wide work before a disruptive operation and apply failures to the affected generation. | Switching views must preserve background work and user input. Restarting one child can interrupt its shared sessions, while independent children can continue. |
| Report uncertain delivery and require explicit retry against the original session. Treat catalog timeout as query-local and cancellation timeout as a recovery hint. | An agent may have acted before a reply was lost. Read-only failures and slow cancellation should leave other or late work intact. |

[Executor and routing](../../src/session_manager.cpp),
[Lifecycle and ownership](../../src/session_manager_lifecycle.cpp),
[Invariants and regression coverage](session-lifecycle.md#invariants-and-regression-coverage).

## Implementation constraints

- **The TUI depends on ACP data types.** Snapshots and events expose
  types from the `acp_v1` namespace for both protocol versions. Changes
  to session state used by the TUI can still affect session handlers,
  snapshot construction, and rendering. [Snapshot types](../../src/session_manager.hpp),
  [Session](../../src/acp_v1.hpp), [Rendering](../../src/tui_render.cpp).
- **Executor stalls cross connection boundaries.** Dedicated children
  isolate process failure, while all connections still share one
  executor. Worker joins and synchronous filesystem work on that
  executor can delay unrelated sessions. The TUI can also wait for
  the command that caused the stall. [Manager loop](../../src/session_manager.cpp),
  [Child replacement](../../src/session_manager_lifecycle.cpp),
  [File mention resolution](../../src/prompt_attachment.cpp).
- **A shared open can delay the next open.** An outstanding abandoned
  handshake retains its slot until the agent replies or the connection
  fails. Existing conversations keep their routes during the wait.
  [Open queue and response routing](../../src/session_manager.cpp),
  [Abandoning a buffer](../../src/session_manager_lifecycle.cpp).
- **Connection recovery depends on agent history and delivery semantics.**
  Mitten keeps local transcripts and uncertain submissions in memory.
  Restoring remote history depends on the agent, and explicit retry can
  repeat work when delivery was uncertain. V2 reduces that risk only
  while the agent remembers the idempotency key. [Disconnect handling](../../src/acp_v1.cpp),
  [Retry behavior](acp-v2.md#retry-uncertain-delivery).
- **Terminal behavior depends on FTXUI internals.** CMake substitutes
  patched FTXUI source for synchronized frame output and a steady block
  cursor, and for distinct CR and LF input. Upstream source changes can
  break configuration or alter terminal behavior. [Frame output patch](../../cmake/FtxuiSynchronizedOutput.cmake),
  [Input parser patch](../../cmake/FtxuiDistinctReturn.cmake).

### Transcript resource usage

- **Memory use during long sessions or terminal handoffs.** The TUI keeps
  one transcript per buffer. The session retains ACP v2 activity state for
  partial updates, and pending publications accumulate while the UI is away.
  Limits bound the size of individual frames, staged replay, and retained
  output per terminal. Ordinary transcript history and unread publication
  events have no aggregate cap.
  [Benchmark](transcript-benchmark.md#effect-of-removing-the-session-transcript),
  [Transcript storage](../../src/transcript_content.hpp),
  [Publication storage](../../src/session_manager.cpp).
- **ACP v2 activity cancellation in snapshots.** The session tracks
  candidate IDs as activity updates arrive. Snapshots copy currently
  eligible IDs and omit pending cancellations. A controlled sweep kept
  eight live candidates while adding up to 16,000 completed tool calls.
  [Benchmark](transcript-benchmark.md#effect-of-tracking-cancellable-activities),
  [Snapshot constructor](../../src/session_manager.cpp).
- **Executor latency under sustained output.** The normal drain limit gives
  commands a chance between batches. Deadline handling drains everything
  currently queued for a due generation, and each batch can publish
  multiple updated snapshots. The regression suite exercises ordering
  and isolation. The benchmark measures the snapshot constructor and
  transcript rendering separately from executor scheduling.
  [Drain and publication](../../src/session_manager.cpp),
  [Manager tests](../../tests/session_manager_test.cpp).

## Where to verify behavior

| Change | Source and behavioral evidence |
| --- | --- |
| Framing, backpressure, EOF, or process cleanup | [Transport implementation](../../src/stdio_transport.cpp), [transport tests](../../tests/stdio_transport_test.cpp), [job-control PTY tests](../../tests/tui_job_control_test.py) |
| Routing, deadlines, or lifecycle | [Manager](../../src/session_manager.cpp), [lifecycle operations](../../src/session_manager_lifecycle.cpp), [manager tests](../../tests/session_manager_test.cpp), [multi-session PTY tests](../../tests/tui_multi_session_test.py) |
| ACP semantics | [ACP v1 tests](../../tests/acp_v1_test.cpp), [ACP v1 turn tests](../../tests/acp_v1_turn_test.cpp), [ACP v2 tests](../../tests/acp_v2_test.cpp) |
| Input, rendering, or terminal handoff | [Keybinding PTY tests](../../tests/tui_keybindings_test.py), [transcript tests](../../tests/tui_transcript_test.cpp), [external-terminal PTY tests](../../tests/tui_external_terminal_test.py) |

[Build and run the suite](../../README.md#run-the-tests).
