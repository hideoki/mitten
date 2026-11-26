# Mitten architecture

Mitten is a terminal client for the Agent Client Protocol (ACP). It runs
agents as child processes over stdio and presents each conversation in a
local buffer. An agent can continue working while the user views another
buffer or gives the foreground terminal to an editor.

- [Concurrent sessions](multi-session-design.md) details routing, open
  reservations, lifecycle states, and recovery.
- [ACP v2 preview](acp-v2.md) details negotiation, replay, prompt delivery,
  and background activity.
- [Agent compatibility](agent-compatibility.md) records behavior observed
  with real agents. [Multi-session review history](multi-session-implementation-issues.md)
  maps earlier findings to regression tests.
- [Usage](usage.md) explains the commands and settings.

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
| Startup and configuration | CLI parsing, foreground-terminal checks, application settings, and resolution of an agent preset or explicit argument vector. See [main.cpp](../src/main.cpp) and [agent_config.cpp](../src/agent_config.cpp). |
| `Tui` and `BufferView` | Active buffer, drafts, attachments, prompt history, form input, transcript layout, and terminal handoff. See [tui_app.hpp](../src/tui_app.hpp) and [tui.cpp](../src/tui.cpp). |
| `SessionManager` | Local handles, connection generations, saved-session reservations, message routing, deadlines, and publications for the TUI. See [session_manager.hpp](../src/session_manager.hpp) and [session_manager.cpp](../src/session_manager.cpp). |
| `acp_v1::Session` | Session state for both ACP versions, including effective settings, turns, replay, interactions, and uncertain submissions. See [acp_v1.hpp](../src/acp_v1.hpp) and [acp_v2.cpp](../src/acp_v2.cpp). |
| `AgentConnection` and `rpc` | Connection-level negotiation and capabilities, JSON-RPC envelopes, and pending outbound calls with their owners, methods, and deadlines. See [agent_connection.hpp](../src/agent_connection.hpp) and [json_rpc.hpp](../src/json_rpc.hpp). |
| `StdioTransport` | Child process, pipe I/O, frame assembly, queue limits, and diagnostics. Its interface carries strings and status. See [stdio_transport.hpp](../src/stdio_transport.hpp) and [stdio_transport.cpp](../src/stdio_transport.cpp). |

The C++23 `mitten_core` library contains the application logic below the
TUI, including the terminal-independent transcript model. It uses Glaze
for JSON and YAML and the platform threads library for concurrency.
The executable adds FTXUI for terminal input and rendering and CLI20 for
command-line parsing. Process and terminal management use POSIX APIs.
Tests use GoogleTest and Python PTY fixtures. [Build targets](../CMakeLists.txt),
[Test registration](../tests/CMakeLists.txt).

## Threads and synchronization

| Execution context | Mutable state and work |
| --- | --- |
| Main thread | Runs the FTXUI event loop. Owns terminal input, event dispatch, all buffer views, layout, and rendering. |
| Manager executor | Owns sessions, connection records, routing tables, open reservations, and protocol deadlines. A condition variable wakes it for a queued command, transport wake, deadline, or shutdown. |
| One stdio worker per live connection | Owns the child and its pipe descriptors. It polls stdin, stdout, and stderr, assembles frames, and offers completed frames to the executor. |
| Helper threads | A timer posts spinner ticks and the UI draws them. `GitBranchStatus` reads Git metadata on a worker and discards results for a superseded directory or buffer. A detached thread reaps the browser launcher by PID. |

The transport queues protect frames, queue accounting, and process status.
The worker releases the transport mutex before waking the manager. The
manager releases its queue mutex before draining a transport or running
a command. The executor drains up to 64 frames from one generation per
normal iteration and then runs a waiting command. Before expiring a
deadline, it drains frames already queued for that generation. The
publication mutex protects snapshots, unread events, and the subscriber.
The subscriber runs under that lock and only posts a UI event. Protocol
log writes use a separate mutex across transport workers.
[Executor and publications](../src/session_manager.cpp),
[Transport queues](../src/stdio_transport.cpp),
[Status helpers](../src/tui.cpp) and [working_directory.cpp](../src/working_directory.cpp).

### Blocking operations

Agent replies arrive asynchronously, including while a different buffer
is visible. Most TUI commands still wait on a future for the executor to
finish the local operation. The wait can include protocol encoding, file
mention resolution, or joining a transport worker during replacement or
cleanup. While the executor joins a worker, every connection waits for
its next dispatch. A worker indexes workspace paths and completes explicit
paths for the file picker. The UI applies results for the current query and
discards superseded results. Attachment reads and prompt-history file
operations run on the UI thread. Editor, pager, and terminal sign-in
commands pause the TUI event loop for the duration
of the handoff. The executor and stdio workers continue to process
eligible work during that handoff.
[Command dispatch](../src/session_manager.hpp),
[Prompt preparation](../src/acp_v1_turn.cpp),
[File operations](../src/prompt_attachment.cpp),
[Workspace file search](../src/workspace_file_search.cpp),
[Prompt archive](../src/prompt_archive.cpp),
[Terminal handoff](../src/tui.cpp).

## Sessions, connections, and buffers

An **agent identity** is the preset name or the explicit argument vector.
A **connection generation** identifies one lifetime of a child and its ACP
connection. A **remote session ID** identifies an agent conversation.
A **local handle** identifies the buffer through a reopen or connection
replacement. The manager's buffer record holds a `Session` and shares
ownership of its connection record. The corresponding TUI buffer holds
the draft and transcript view. A disconnected buffer can keep its session
ID and history after the manager has retired the transport.
[Manager records](../src/session_manager.hpp),
[Buffer lifecycle](../src/session_manager_lifecycle.cpp).

In the default `shared` mode, several sessions can use one initialized
child, with multiple turns outstanding. The agent controls their scheduling.
In `per-session` mode, each conversation starts its own child and performs
its own initialization. Reopening history on a fresh child depends on
the agent's ability to load that saved session. A saved-session catalog
can reuse a live connection or initialize a temporary child without
attaching a conversation. [Connection modes and catalog](multi-session-design.md#buffers-and-connections),
[Catalog lifecycle](multi-session-design.md#browse-or-close-sessions).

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

`main` reads settings, applies command-line ACP overrides, and passes the
startup directory, command, and any saved-session ID to the TUI. The
diagram shows successful negotiation. If a v2 initialize reply selects
v1, Mitten starts a fresh child with a new generation and sends v1
initialization. ACP v1 is the default. A v1 authentication-required reply
can pause setup until sign-in succeeds. Preset settings can add
configuration requests after creating a session.
[Startup](../src/main.cpp), [Negotiation](../src/agent_connection.cpp),
[Session setup](../src/acp_v1.cpp), [ACP v2 initialization](acp-v2.md#negotiate-a-connection).

Starting from the catalog uses the same managed setup path. The manager
reserves a saved identity before opening and allows one open handshake
at a time on each connection. Attached sessions continue to receive
updates. The session stages early updates with limits of 65,536 updates
and 64 MiB of IDs and payloads. It applies them only after successful
setup and any required replay validation. An abandoned
open can hold its slot until the outstanding reply arrives so that late
history cannot enter the next session. Switching to an existing buffer
changes UI selection only. A delayed open takes focus only if the
navigation that requested it is still current.
[Open and replay sequence](multi-session-design.md#open-and-restore-a-buffer),
[Selection and focus](../src/tui_sessions.cpp).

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
`CreatingSession` or `LoadingSession`. A v1 open can wait in
`AuthenticationRequired` until sign-in succeeds. A v2 resume can enter
`Running` if replay reports ongoing work. Setup failure or disconnect
can move a buffer to `Failed`. A rejected open can return to the
previous session if it was still usable. Configuration writes, sign-out,
remote close, and history deletion have their own states. A catalog-only
context enters `Closed` after initialization.
[Full state table](multi-session-design.md#session-states-and-transitions),
[State definition](../src/acp_v1.hpp).

### Closing, cancellation, and recovery

- **Close.** The manager checks for pending work. If the agent supports
  remote close, an accepted or already-absent result removes the buffer.
  A refusal leaves it open. Local detach removes the route for that
  session and discards later updates. Removing a dedicated buffer reaps
  its child. A shared child can stay alive with zero conversation buffers.
  Saved history deletion is a separate catalog operation.
- **Cancel.** The session sends `session/cancel` and continues receiving
  updates. The v1 prompt result or the v2 foreground and submission state
  settles cancellation. After 10 seconds Mitten reports a stalled
  cancellation and can still accept a late completion. A stopped child
  pauses control deadlines and clears the active cancellation timer.
- **Timeout and termination.** Setup calls for new, load, resume, and
  agent sign-in have a two-minute deadline. Other control calls have
  30 seconds. A list timeout fails that query. Other expired control
  calls retire the connection because the remote outcome is uncertain.
  A prompt can wait indefinitely. On child exit, the manager processes
  complete frames queued before the disconnect, clears the retired
  generation's routes, and publishes failure to its affected buffers.
- **Recovery.** Restart and terminal sign-in can replace a whole
  connection. Terminal sign-in reserves the connection during the
  interactive command. Failure releases the reservation, and success
  retires the child and initializes its replacement. Ordinary
  disruptive operations check pending work across
  that connection. A confirmed forced restart or a restart of a stopped
  child can interrupt work there. Restart can restore the invoking
  conversation or start a fresh buffer. Other buffers from the retired
  child stay readable and disconnected. Manual reopen preserves its
  local handle and can bind it to a compatible shared child or a new
  child. Uncertain prompt delivery requires explicit retry in the
  original session. V2 resends the original idempotency key.

[Close and recovery implementation](../src/session_manager_lifecycle.cpp),
[Deadline and disconnect handling](../src/session_manager.cpp),
[Recovery sequence](multi-session-design.md#recover-from-an-unresponsive-connection),
[Retry checks](../src/acp_v2.cpp).

## Protocol and transport

`StdioTransport` adds newline delimiters to outbound messages and
assembles complete inbound frames, with an 8 MiB limit per frame. It
uses separate pipes for protocol stdout and diagnostic stderr, bounds
pending writes, and pauses stdout reads when the receive queue fills.
After a write failure it stops accepting sends and
allows remaining output to arrive for a limited period. The disconnect
diagnostic can include the child's exit status and up to 4 KiB of its
final stderr. Optional protocol logging writes complete raw frames with
their direction and connection generation.
[Stdio transport](../src/stdio_transport.cpp).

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
[Child lifetime](../src/stdio_transport.cpp),
[Spawn arguments](../src/process_spawn.hpp),
[Shutdown](../src/tui.cpp) and [session_manager.cpp](../src/session_manager.cpp).

`AgentConnection` decodes the envelope and looks up a response by its
typed outbound RPC ID. The manager routes that response to the recorded
owner. It routes updates by remote session ID and inbound requests by
their session or parent request scope. Agent-side request cancellation
uses a separate inbound ID table. The connection ignores responses
without matching pending calls. V2 distinguishes absent and null IDs, reports
null-ID errors as connection diagnostics, and can fail a connection for
a malformed response to a known pending request.
[Envelope validation](../src/agent_connection.cpp),
[Routing table](multi-session-design.md#route-wire-messages).

| Concern | ACP v1 | ACP v2 preview |
| --- | --- | --- |
| Restore history | Prefers `session/load`. Negotiated `session/resume` can preserve the existing view without replay. | Full resume requires a `replay_complete` marker and a current `state_update` before the valid resume result. |
| Prompt lifecycle | One outstanding prompt per session. Mitten renders the submitted text locally, and the prompt response settles the turn. | Concurrent submissions are tracked by RPC ID and idempotency key. The result acknowledges insertion, `user_message` supplies the transcript entry, and foreground state independently reports work and completion. |
| Interactions and options | Tool permission requests, elicitation, Mitten-managed agent or terminal sign-in, and capability-gated session options such as system prompts, extra directories, and MCP servers. | Session- or request-scoped elicitation, typed configuration values, and direct sign-in with the agent. The preview rejects v1-only session options. |
| Activity | Streams text, thoughts, and tool updates into the session. | Also tracks terminals, subagents, and background activity. Reported background work can outlive foreground completion, and activity-specific cancellation depends on capabilities. |

[ACP v1 session and turn handling](../src/acp_v1.cpp) and
[acp_v1_turn.cpp](../src/acp_v1_turn.cpp),
[ACP v2 semantics](acp-v2.md),
[Activity handling](../src/acp_v2_tools.cpp).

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
[Prompt and interaction state](../src/acp_v1_turn.cpp),
[URL review](../src/tui_form.cpp), [Catalog interactions](../src/tui_catalog.cpp).

## TUI architecture

- **Commands.** The TUI calls named `SessionManager` operations with a
  buffer target. The executor checks the target and any in-progress
  connection transition before invoking the session. It then updates
  routes and publishes the updated buffer state. Callers receive
  a single result for dispatch and the requested operation.
  [Manager API](../src/session_manager.hpp),
  [Command completion](../src/session_manager.cpp).
- **Publication.** The executor publishes immutable, revisioned
  `SessionSnapshot` values alongside ordered transcript events and
  one-shot results. Publications are per buffer. Repaint notifications
  can coalesce, while unread events accumulate until the UI consumes
  them. A transcript reset supersedes earlier unread events for that
  buffer. Catalog and other result slots hold the latest unread value.
  [Snapshot and publication types](../src/session_manager.hpp),
  [Publication store](../src/session_manager.cpp).
- **Input.** The event handler applies pending publications before
  processing a key. It discards a key meant for an interaction that was
  replaced in the meantime. Context routes keys to the buffer switcher,
  dialogs, command palette, transcript controls, or text entry.
  Configurable bindings map strokes or chords to actions. Local modal
  cancellation and agent turn cancellation are separate actions.
  [Dispatch](../src/tui_input.cpp), [Keybinding loader](../src/keybindings.cpp),
  [Default bindings](keybindings.md).
- **Rendering and transcript.** The renderer combines the active snapshot
  with local view state. `TranscriptContent` merges message chunks and
  updates activities by identity. The session uses that model for
  protocol-side lookup and the view applies the same event model to its
  own transcript. The TUI transcript owns cached rows, detail expansion,
  scroll position, transcript search, and file-link discovery. The agent
  reply layout reuses stable rows and reflows the tail as Markdown arrives.
  Inactive views keep consuming their own events. [Rendering](../src/tui_render.cpp),
  [Transcript model](../src/transcript_content.cpp),
  [Transcript view](../src/tui_transcript.cpp),
  [Markdown layout](../src/tui_markdown.cpp).
- **External commands.** The TUI unsubscribes and restores terminal I/O
  before invoking an editor, pager, or reviewed terminal sign-in command
  in the foreground process group. It resubscribes and reads accumulated
  publications when the command returns. The editor and pager use the
  invoking buffer's directory. An editor result applies only to the
  originating buffer and edit operation if its draft still matches.
  [Terminal handoff](../src/tui.cpp),
  [Interactive process](../src/interactive_command.cpp),
  [Editor](../src/tui_commands.cpp) and [pager](../src/tui_links.cpp),
  [External command settings](configuration.md#external-commands).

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

[Executor and routing](../src/session_manager.cpp),
[Lifecycle and ownership](../src/session_manager_lifecycle.cpp),
[Invariants and regression coverage](multi-session-design.md#invariants-and-regression-coverage).

## Component boundary review

The post-multi-session review identified three opportunities. The first
change introduced named commands at the TUI boundary.
[GitHub issue #12](https://github.com/hideoki/mitten/issues/12).

| Finding | Simplification opportunity |
| --- | --- |
| The TUI submitted callbacks that invoked mutable `Session` methods. Catalog callers also unwrapped separate dispatch and operation results. | Give `SessionManager` named commands with one result per call. Keep target and transition checks, route updates, and publication on the executor. Keep ACP behavior in `Session`. [Manager API](../src/session_manager.hpp), [Catalog query](../src/tui_catalog.cpp). |
| A manager buffer caches its connection generation in its target. Fallback, reopen, and terminal sign-in update that copy. | Derive the target from the stable buffer handle and current connection. Keep the generation in published snapshots so commands from an older view can still be rejected. [Manager records](../src/session_manager.hpp), [Fallback](../src/session_manager.cpp), [Rebinding and sign-in](../src/session_manager_lifecycle.cpp). |
| A prompt draft and cursor move between the TUI's active input and per-buffer storage. Closing a buffer or applying an editor result must select the right storage. | Give each buffer a single draft and cursor and bind the prompt input to them. Cover cursor restoration, draft discard, and editor handoff across buffer switches. [Buffer selection](../src/tui_sessions.cpp), [Editor](../src/tui_commands.cpp). |

The executor's route indexes record which IDs it has installed for each
buffer. They let it remove old routes after the session changes. The
immutable snapshots give the TUI a stable view while the executor
continues to process messages.
[Route maintenance and publication](../src/session_manager.cpp).

## Known limitations and technical debt

### Confirmed observations

- **The TUI depends on ACP data types.** Snapshots and events expose
  types from the `acp_v1` namespace for both protocol versions. Changes
  to session state used by the TUI can still affect session handlers,
  snapshot construction, and rendering. [Snapshot types](../src/session_manager.hpp),
  [Session](../src/acp_v1.hpp), [Rendering](../src/tui_render.cpp).
- **Executor stalls cross connection boundaries.** Dedicated children
  isolate process failure, while all connections still share one
  executor. Worker joins and synchronous filesystem work on that
  executor can delay unrelated sessions. The TUI can also wait for
  the command that caused the stall. [Manager loop](../src/session_manager.cpp),
  [Child replacement](../src/session_manager_lifecycle.cpp),
  [File mention resolution](../src/prompt_attachment.cpp).
- **A shared open can delay the next open.** An outstanding abandoned
  handshake retains its slot until the agent replies or the connection
  fails. Existing conversations keep their routes during the wait.
  [Open queue and response routing](../src/session_manager.cpp),
  [Abandoning a buffer](../src/session_manager_lifecycle.cpp).
- **Connection recovery depends on agent history and delivery semantics.**
  Mitten keeps local transcripts and uncertain submissions in memory.
  Restoring remote history depends on the agent, and explicit retry can
  repeat work when delivery was uncertain. V2 reduces that risk only
  while the agent remembers the idempotency key. [Disconnect handling](../src/acp_v1.cpp),
  [Retry behavior](acp-v2.md#retry-uncertain-delivery).
- **Terminal behavior depends on FTXUI internals.** CMake substitutes
  patched FTXUI source for synchronized frame output and a steady block
  cursor, and for distinct CR and LF input. Upstream source changes can
  break configuration or alter terminal behavior. [Frame output patch](../cmake/FtxuiSynchronizedOutput.cmake),
  [Input parser patch](../cmake/FtxuiDistinctReturn.cmake).

### Transcript resource usage

- **Memory use during long sessions or terminal handoffs.** The session
  and view keep separate transcript models, and pending publications
  accumulate while the UI is away. Frame, replay, and per-terminal
  limits bound specific inputs. Ordinary transcript history and unread
  publication events have no aggregate cap. An interleaved four-session
  benchmark measured growth in both models even with regular event drains.
  [Benchmark](transcript-benchmark.md#resident-memory-and-payload),
  [Transcript storage](../src/transcript_content.hpp),
  [Publication storage](../src/session_manager.cpp).
- **Snapshot cost grows with historical ACP v2 activities.** When a session
  can submit, its snapshot enumerates transcript activities and checks each
  for cancellation eligibility. A controlled sweep measured higher cost
  with more completed activities and a fixed number of live activities.
  [Benchmark](transcript-benchmark.md#cost-of-historical-activities),
  [Snapshot constructor](../src/session_manager.cpp).
- **Executor latency under sustained output.** The normal drain limit gives
  commands a chance between batches. Deadline handling drains everything
  currently queued for a due generation, and each batch can publish
  multiple updated snapshots. The regression suite exercises ordering
  and isolation. The benchmark measures the snapshot constructor and
  transcript rendering separately from executor scheduling.
  [Drain and publication](../src/session_manager.cpp),
  [Manager tests](../tests/session_manager_test.cpp).

## Where to verify behavior

| Change | Source and behavioral evidence |
| --- | --- |
| Framing, backpressure, EOF, or process cleanup | [Transport implementation](../src/stdio_transport.cpp), [transport tests](../tests/stdio_transport_test.cpp), [job-control PTY tests](../tests/tui_job_control_test.py) |
| Routing, deadlines, or lifecycle | [Manager](../src/session_manager.cpp), [lifecycle operations](../src/session_manager_lifecycle.cpp), [manager tests](../tests/session_manager_test.cpp), [multi-session PTY tests](../tests/tui_multi_session_test.py) |
| ACP semantics | [ACP v1 tests](../tests/acp_v1_test.cpp), [ACP v1 turn tests](../tests/acp_v1_turn_test.cpp), [ACP v2 tests](../tests/acp_v2_test.cpp) |
| Input, rendering, or terminal handoff | [Keybinding PTY tests](../tests/tui_keybindings_test.py), [transcript tests](../tests/tui_transcript_test.cpp), [external-terminal PTY tests](../tests/tui_external_terminal_test.py) |

[Build and run the suite](../README.md#run-the-tests).
