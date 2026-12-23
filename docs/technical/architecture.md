# Mitten architecture

Mitten runs ACP agents as child processes over stdio. Each conversation
has a local buffer; protocol work can continue while the UI is displaying
another buffer or has yielded the terminal.

This reference describes component boundaries, concurrency, and
architectural invariants. For client behavior and limits, see the
[specification](specification.md). For identities, routing, session state,
and recovery, see [session lifecycle](session-lifecycle.md). For input
and rendering, see [TUI](tui.md). The [documentation index](../README.md)
maps tasks to references and tests.

## Architectural invariants

Changes must preserve these design constraints. See
[interaction safety](session-lifecycle.md#interaction-safety) for permission
confirmation and reply delivery.

| Invariant | Why it matters |
| --- | --- |
| Keep wire framing and child I/O in the transport, envelope decoding and request correlation in the connection, buffer routing in the manager, ACP semantics in the session, and presentation in the TUI. | Protocol work must continue while the TUI is paused, and rendering must be independent of pipe readiness. |
| The executor is the sole writer of live session, connection, and route state. The UI owns its views and consumes immutable snapshots. Transport callbacks post wakes after releasing the transport lock. The subscriber only posts a UI event. | This keeps mutations ordered, avoids lock cycles, and lets UI rendering use a stable view. |
| Keep a session's connection record alive for the lifetime of its binding. Retiring a generation detaches its transport from the record and requests a stop before the manager releases the record. The transport reaper joins the worker and discards undelivered frames. Load, resume, delete, or rename a saved session only after the same agent's retired children exit. Ignore wakes and commands for replaced generations. | A session keeps a reference to its protocol connection. Late work must never reach a replacement child or a different buffer. A retired child can hold agent-side session state until it exits. |
| Scope wire IDs to the connection, preserve their JSON types, and keep inbound and outbound ID tables separate. Validate the handle, generation, and interaction sequence when answering. | Different sessions, peers, and replacement children can reuse IDs. A delayed response must not be routed to a different interaction. |
| Reserve one open at a time per connection and commit staged history only after the matching open succeeds. Keep detached IDs out of unrelated opens. | Early or late replay must not overwrite another conversation or erase readable history after a rejected load. |
| Route frames in order within each generation. Drain queued frames before applying a worker disconnect report or expiring a request. Stop routing frames for the generation immediately on a fatal protocol decoding error. Keep unread events until consumed unless the transcript resets. | A final reply can settle delivery or cancellation before a transport failure is reported. A fatal protocol failure takes precedence over later frames and the worker report. A coalesced repaint must carry all applicable transcript changes. |
| Keep drafts, view state, transcript, and relative paths scoped to the owning buffer. Check connection-wide work before a disruptive operation and apply failures to the affected generation. | Switching views must preserve background work and user input. Restarting one child can interrupt its shared sessions, while independent children can continue. |
| Report uncertain delivery and require explicit retry against the original session. Keep [request-local timeouts](specification.md#timeouts-and-resource-limits) isolated and treat cancellation timeout as a recovery hint. | An agent may have acted before a reply was lost. Read-only failures, a title change that later listings reveal, and slow cancellation should leave other or late work intact. |

[Executor](../../src/session_manager_executor.cpp),
[Routing](../../src/session_manager_routing.cpp),
[Lifecycle and ownership](../../src/session_manager_lifecycle.cpp),
[Invariants and regression coverage](session-lifecycle.md#invariants-and-regression-coverage).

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
| `Tui` and `BufferView` | Active buffer, drafts, attachments, prompt history, form selection and completion, transcript layout, and terminal handoff. See [tui_app.hpp](../../src/tui_app.hpp) and [tui.cpp](../../src/tui.cpp). |
| `FormEditor` | Field values, focus, choice navigation, validation, text input, and rendering for one separate or inline form. It reads the caller's form on each call and returns the chosen action; the owning flow finishes the form and supplies workspace-specific value hooks. See [tui_form_editor.hpp](../../src/tui_form_editor.hpp). |
| `SessionManager` | Local handles, connection generations, saved-session reservations, message routing, deadlines, and snapshot construction. See [manager API](../../src/session_manager.hpp) and [private executor and routing state](../../src/session_manager_impl.hpp). The implementation is split into [commands and API delegation](../../src/session_manager.cpp), the [executor](../../src/session_manager_executor.cpp) (wakes, drains, deadlines, transport retirement), [routing](../../src/session_manager_routing.cpp), [lifecycle and opens](../../src/session_manager_lifecycle.cpp), and [publication and diagnostics](../../src/session_manager_publication.cpp). |
| `SessionPublicationStore` | Retains the latest immutable snapshot and unread updates for each buffer, stores diagnostic results, and coalesces subscriber notifications. See [publication types](../../src/session_publication.hpp) and [publication storage](../../src/session_publication_store.cpp). |
| `acp::Session` | Session state for both ACP versions, including effective settings, turns, replay, interactions, and uncertain submissions. Its `ActivityTracker` merges ACP v2 activity updates and maintains cancellation candidates. See [session](../../src/acp_session.hpp) and [activity tracker](../../src/activity_tracker.hpp). The implementation is split into [shared lifecycle](../../src/acp_session.cpp), [settings and authentication](../../src/acp_session_config.cpp), [turns and interactions](../../src/acp_turn.cpp), [session updates](../../src/acp_updates.cpp), [ACP v1 setup and responses](../../src/acp_v1.cpp), [ACP v2 setup, replay, and turns](../../src/acp_v2.cpp), and [ACP v2 activities](../../src/acp_v2_tools.cpp). |
| `AgentConnection` and `rpc` | Connection-level negotiation and capabilities, JSON-RPC envelopes, and pending outbound calls with their owners, methods, and deadlines. See [agent_connection.hpp](../../src/agent_connection.hpp) and [json_rpc.hpp](../../src/json_rpc.hpp). |
| `StdioTransport` | Child process, pipe I/O, frame assembly, queue limits, and diagnostics. Its interface carries strings and status. See [stdio_transport.hpp](../../src/stdio_transport.hpp) and [stdio_transport.cpp](../../src/stdio_transport.cpp). |

The C++23 `mitten_core` library contains the application logic below the
TUI, including the terminal-independent transcript model. It uses Glaze
for JSON and YAML and the platform threads library for concurrency.
The TUI libraries add FTXUI for terminal input and rendering, and the
executable adds CLI20 for command-line parsing. The internal `mitten_tui_support` static library
compiles the transcript, row, Markdown, style, quota, and tool detail rendering
once for the executable, the TUI tests, and the transcript benchmark. It
depends on `mitten_core` and the FTXUI DOM and keeps Glaze private. The
internal `mitten_tui_form` library adds the form editor and shared selection
and text-input helpers on top of it with FTXUI components, so the TUI tests
exercise forms without the `Tui` class. The internal `mitten_tui_app`
library holds `Tui` and the build information on top of both. The executable
adds only [main.cpp](../../src/main.cpp) to it, and the
[in-process TUI tests](test-strategy.md#in-process-tui-tests) link the same library.
Process and terminal management use POSIX APIs.
Tests use GoogleTest and Python PTY fixtures. [Build targets](../../CMakeLists.txt),
[Test registration](../../tests/CMakeLists.txt).

### Queue library

`UniqueQueue` and `ByteFrameQueue` form the header-only `mitten::queues`
target in [`libs/queues`](../../libs/queues/CMakeLists.txt), which
`mitten_core` links publicly. The library depends only on the C++23 standard
library. Neither queue is thread-safe: the owner provides synchronization, as
well as any limits, wakeups, and backpressure.

Another CMake project that includes Mitten as a Git submodule can add this
directory alone, without configuring Mitten or fetching its dependencies:

```cmake
add_subdirectory(third_party/mitten/libs/queues)
target_link_libraries(example PRIVATE mitten::queues)
```

Include the headers as `<mitten/unique_queue.hpp>` and
`<mitten/byte_frame_queue.hpp>`. The `Queues.ExternalConsumer` test builds and
runs a [minimal external project](../../tests/queues_consumer/CMakeLists.txt)
this way.

## Threads and synchronization

| Execution context | Mutable state and work |
| --- | --- |
| Main thread | Runs the FTXUI event loop. Owns terminal input, event dispatch, all buffer views, layout, and rendering. |
| Manager executor | Owns sessions, connection records, routing tables, open reservations, and protocol deadlines. A condition variable wakes it for a queued command, transport wake, deadline, or shutdown. Transport wakes are deduplicated per connection generation in a [unique FIFO](../../libs/queues/include/mitten/unique_queue.hpp) until the executor takes the generation, so a repeated wake keeps its place and a drained generation can be queued again. |
| One stdio worker per live connection | Owns the child and its pipe descriptors. It polls stdin, stdout, and stderr, assembles frames, and offers completed frames to the executor. |
| Manager transport reaper | Owns transports of retired generations until their workers end the child and exit. It joins each worker in retirement order. |
| UI timer | Posts ticks for visible activity and elapsed time, and wakes the UI when a prefix hint or a scheduled prompt becomes due. The UI decides what to draw and submits due prompts. |
| File search and Git status workers | Read workspace paths and Git metadata. The UI uses result revisions to ignore outdated requests. |
| Prompt archive worker | Runs archive reads, writes, and clears in queue order. The UI owns each buffer's in-memory history and applies archive replies by operation ID. |
| External command and export workers | Write selected text to the clipboard command, reap background openers, and export a copy of the event trace. The UI applies completion results and shows failures. |

The transport queues protect frames, queue accounting, and process status.
The worker releases the transport mutex before waking the manager. The
manager releases its queue mutex before draining a transport or running
a command. The executor drains up to 64 frames from one generation per
normal iteration and then runs a waiting command. Before expiring a
deadline, it drains frames already queued for that generation. The
publication store uses one mutex for snapshots, unread events, diagnostic
results, and the subscriber. The callback runs under that lock and only
posts a UI event. Detaching the subscriber waits for an in-flight callback.
`read()` and `read_all()` rearm notifications, while taking a diagnostic
result uses a try-lock and leaves the notification state alone. Protocol log
writes use a separate mutex across transport workers.
[Executor](../../src/session_manager_executor.cpp),
[Publication synchronization](../../src/session_publication_store.cpp),
[Transport queues](../../src/stdio_transport.cpp),
[Status helpers](../../src/tui.cpp) and [working_directory.cpp](../../src/working_directory.cpp).

### Blocking operations

Agent replies arrive asynchronously, including while a different buffer
is visible. Most TUI commands still wait on a future for the executor to
finish the local operation. The wait can include protocol encoding, file
mention resolution, applying staged replay when an open succeeds, or
draining queued frames before a deadline. A graceful restart and the
reconnect after terminal sign-in join the old worker so they can route its
trailing frames. While the executor joins a worker, every connection waits
for its next dispatch. Closing a dedicated buffer, a forced restart, and
other retirements hand the worker to the transport reaper instead, so a
child that ignores EOF or TERM does not hold the executor for its grace
periods. Loading, resuming, deleting, or renaming a saved session waits
on the executor until the same agent's retired children exit. The close
itself returns at once, but a later conflicting operation can wait for the
grace periods, and unrelated commands queued during that wait wait with
it. A buffer's reservation keeps other buffers from taking its saved
session during delayed setup, such as sign-in or option review. The
[manager latency benchmark](../benchmarks/manager-latency.md) records
these costs. Attachment reads and workspace path validation still
run on the UI thread. A worker indexes workspace paths and completes
explicit paths for the file picker. Changing the roots, closing the picker,
or switching buffers cancels its index scan. The same worker handles
[new session directory completion](../user/usage.md#open-and-switch-sessions).
It lists up to 100 matching directories and uses
`git worktree list --porcelain -z` for empty or slash-terminated paths.
Each directory query supersedes the previous scan. The palette consumes
only the current result and keeps manual submission independent of discovery.
Archive operations, clipboard
writes, and trace exports run on workers. Editor, pager, terminal sign-in,
and foreground opener commands pause the UI event loop. The executor and
stdio workers continue processing eligible work during those handoffs.
[Command dispatch](../../src/session_manager_impl.hpp),
[Prompt preparation](../../src/acp_turn.cpp),
[File operations](../../src/prompt_attachment.cpp),
[Workspace file search](../../src/workspace_file_search.cpp),
[Prompt archive](../../src/prompt_archive.cpp),
[Terminal handoff](../../src/tui.cpp).

## Protocol and transport

`StdioTransport` adds newline delimiters to outbound messages and
assembles complete inbound frames. It uses separate pipes for protocol
stdout and diagnostic stderr. The send queue rejects a frame that would
exceed its byte or frame limit. When it rejects a required JSON-RPC reply,
the manager stops dispatching for the affected generation and retires the
connection. The worker pauses stdout reads when the receive queue reaches
its thresholds and resumes reading after the queue drains below them. After
a pipe write failure, the worker stops accepting sends and reads remaining
output until it reaches EOF or its output timeout.
The disconnect diagnostic can include the child's exit status and up to 4 KiB
of its final stderr. See the [protocol log](diagnostics.md#protocol-log) for
the timing and scope of recorded frames.
[Stdio transport](../../src/stdio_transport.cpp) ·
[Reply delivery failures](session-lifecycle.md#reply-delivery-failures)

Each direction uses a byte-counted frame queue. The send total includes
newline delimiters and counts frames until the worker takes them for
writing. The receive total counts complete inbound message bodies. A
bounded drain delivers pending disconnect and job-control reports once
the receive queue is empty.
[Frame queue](../../libs/queues/include/mitten/byte_frame_queue.hpp) ·
[Queue tests](../../tests/byte_frame_queue_test.cpp).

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
stops and joins the live workers and the transport reaper.
[Child lifetime](../../src/stdio_transport.cpp),
[Spawn arguments](../../src/process_spawn.hpp),
[Shutdown](../../src/tui.cpp) and [manager executor](../../src/session_manager_executor.cpp).

`AgentConnection` handles envelope decoding, negotiation, and outbound
request tracking. `SessionManager` owns the routing indexes for each
connection. The indexes record which IDs each buffer owns so the manager
can remove old routes when a session changes. `Session` applies the
incoming messages using the semantics of the negotiated protocol.
[Envelope validation](../../src/agent_connection.cpp) ·
[Routing table](session-lifecycle.md#route-wire-messages) ·
[Protocol support](specification.md#acp-support)

## Implementation constraints

- **Session data and implementation headers.** The TUI uses the manager API,
  published session types, and normalized `mitten::acp` data for both protocol
  versions. The manager keeps its executor, connection records, and dispatch
  templates in its private implementation. The normalized data headers carry
  raw JSON as owned text. Wire metadata and Glaze serialization live with the
  protocol implementation. `mitten::acp::wire` holds DTOs whose shape is the
  same in both versions. `wire::v1` and `wire::v2` hold version-specific
  shapes in the translation unit that encodes or decodes them. Targets that
  use Glaze declare it as a private dependency. [Session types](../../src/session_types.hpp),
  [Published data](../../src/session_publication.hpp),
  [ACP wire metadata](../../src/acp_wire.hpp),
  [Header dependency benchmark](../benchmarks/header-dependencies.md).
- **Executor stalls cross connection boundaries.** Dedicated children isolate
  process failures. All connections still share the executor. See
  [blocking operations](#blocking-operations).
- **Open and recovery depend on agent responses.** See the
  [open transaction](session-lifecycle.md#open-and-restore-a-buffer) and
  [recovery rules](session-lifecycle.md#replace-or-recover-a-connection).
- **Terminal behavior depends on FTXUI internals.** See
  [terminal constraints](tui.md#terminal-constraints).

### Transcript resource usage

- **Memory use during long sessions or terminal handoffs.** Each TUI buffer
  owns its transcript. Session activity records retain data needed for partial
  updates; unread publications accumulate while the UI is away. See the
  [resource limits](specification.md#timeouts-and-resource-limits) for current caps.
  [Benchmark](../benchmarks/transcript-benchmark.md#effect-of-removing-the-session-transcript),
  [Transcript storage](../../src/transcript_content.hpp),
  [Publication storage](../../src/session_publication_store.cpp).
- **ACP v2 activity cancellation in snapshots.** The activity tracker indexes
  candidate IDs as updates arrive. The session applies its lifecycle guards,
  then the snapshot copies eligible IDs and omits pending cancellations. The
  work scales with candidates and pending cancellations.
  [Benchmark](../benchmarks/transcript-benchmark.md#effect-of-tracking-cancellable-activities),
  [Activity tracker](../../src/activity_tracker.cpp),
  [Snapshot constructor](../../src/session_manager_publication.cpp).
- **Executor latency under sustained output.** The normal drain limit gives
  commands a chance between batches. Deadline handling drains everything
  currently queued for a due generation, and each batch can publish
  multiple updated snapshots. The regression suite exercises ordering
  and isolation. The transcript benchmark measures the snapshot constructor
  and transcript rendering separately from executor scheduling. The manager
  latency benchmark measures command wait under streaming, replay, deadline,
  and shutdown workloads.
  [Manager latency benchmark](../benchmarks/manager-latency.md),
  [Drain](../../src/session_manager_executor.cpp),
  [Publication](../../src/session_manager_publication.cpp),
  [Manager tests](../../tests/session_manager_test.cpp).
