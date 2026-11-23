# Concurrent sessions in Mitten

A user can start a turn in directory A, open a conversation in directory B, and answer a question from A while B continues running. Each conversation has an explicit owner throughout its lifetime, including periods when the terminal is displaying an editor, a picker, or another conversation.

## Ownership and execution

By default, use one shared agent connection for the selected startup preset. Multiple sessions share initialization, authentication and the child process. This permits interleaved turns and keeps agent resource usage independent of the number of idle buffers. Actual simultaneous execution depends on the agent. Surface an agent's rejection of a second open or turn on the requesting operation.

For agents limited to one live session per process, add an optional preset field `connection-mode` with values `shared` (default) and `per-session`. In the latter mode allocate a child for each new or loaded buffer, using the same connection implementation and startup configuration. Initialize and authenticate each child as required. Report spawn, authentication and open failures on the originating operation and reap an unused child after a failed or abandoned open. Avoid detecting this mode by retrying rejected operations, since a timeout can follow successful creation or prompt delivery.

Run catalog queries on the invoking connection, creating a temporary connection when no live buffer is available. A catalog entry already open under this preset selects the existing handle. For another entry, per-session mode requires the agent to support reopening its saved history from a fresh process. If it cannot, report the load failure. New independent conversations can still run in parallel. Serialize complete protocol log records across writers and identify their connection in diagnostics.

| Owner | State and operations |
| --- | --- |
| StdioTransport | Child lifetime, framed input and output queues, backpressure, protocol log and final drain. |
| AgentConnection | Initialize and negotiate once per child, manage auth and capabilities, allocate RPC IDs, correlate responses, decode version-specific messages and route them. Own the transport. |
| Session | Working directory, effective session settings, turn and cancellation state, submissions with uncertain delivery, transcript content, activities, plan, usage, pending questions and response validation. Apply protocol events and initiate targeted operations. |
| SessionManager | Own the connections and open sessions. Reserve opens, register routes, manage close and disconnect, serialize commands with received events and publish changes to subscribers. |
| TUI | Select a local session handle, render snapshots and submit commands. Keep drafts, queued attachments, cursor, scroll, selection and unfinished form input per handle. Own terminal handoff, key sequences, spinner and Git branch lookups. |

Run the manager on a single executor independent of FTXUI. Enqueue UI commands and transport wakeups there. Drain frames in wire order, including complete frames preceding EOF. Process bounded batches so a busy stream cannot starve commands. Publish immutable session snapshots or ordered deltas with session handles and revisions. Coalesce repaint notifications, retaining the latest state and all transcript entries. When the UI resumes after terminal handoff it can read the latest revision. Only the manager executor mutates protocol state. On shutdown detach the UI subscriber, stop accepting commands, drain and reap all children and join workers before destroying callback targets.

A command captures its target when the user invokes it. The manager checks the session's current lifecycle, capabilities and, for a question, its exact request token before sending. It returns acceptance or failure to that target. A delayed editor, picker or branch lookup also captures its handle and operation token. Closing a view, rendering it or switching focus has no protocol side effects. Preserve newer draft edits if submission or editor completion arrives late.

## Addressing and routing

Assign a monotonically allocated local handle before sending an open request. Keep it stable across attachment to a remote ID and across an explicit reopen after disconnect. Scope each remote ID and pending RPC to a globally unique connection generation. A replacement child gets a fresh generation even when it selects the same ACP version.

| Incoming message | Destination |
| --- | --- |
| Response | Look up the original outbound RPC ID in the generation's pending table. Record operation kind and owner (connection, catalog query, open transaction or session) on send. Consume once. Preserve numeric and string ID types. |
| Session notification or agent request | Look up the remote session ID. Dispatch directly to an established session, including while another session opens. |
| Request-scoped elicitation | Resolve its parent RPC in the pending table. Present it under the originating operation, including during initialization or open. |
| Cancellation of an agent request | Resolve the inbound request ID in a separate table. Withdraw the matching question and invalidate its UI token. |
| Connection message or child exit | Handle at connection scope. Publish effects to every attached session if the connection ends. |

Serialize new/load handshakes per connection because early updates for a newly allocated remote ID can precede its response. Continue serving all established sessions during a handshake. Stage early events by candidate remote ID with the existing replay count and byte limits across the whole transaction. On success commit only the matching stream in arrival order. On rejection, limit overflow or disconnect discard staged state, invalidate the transaction and report the failure. Never adopt a late response from an abandoned handshake. Reject unroutable agent requests with the applicable protocol error and drop unrelated notifications. Questions addressed to a known opening target can be answered through its provisional handle before open completes. For an unknown new ID, reject a question that requires a reply before ownership can be established.

Keep the v1 prompt response and v2 foreground snapshot rules inside the session protocol handlers. A v2 submission acknowledgement settles insertion while state updates drive activity. Keep message IDs, tool IDs, permission queues and retry decisions session-local. Disconnect marks outstanding submissions with ambiguous delivery as uncertain. Require explicit retry.

## Opening, switching and closing

- Startup creates or reopens the first buffer through the same manager operations used later. Pass the resolved directory and preset MCP configuration with each open. New sessions apply configured defaults independently. Reopened sessions adopt the agent's effective settings.
- Extend `new-session` with an optional directory argument. Treat the complete argument as one path, resolve relative paths against the invoking session (startup directory if none), validate an accessible directory, and send its absolute path. Keep the Mitten process directory stable. Resolve attachments, transcript links, snippets with directory scope, editor launches and Git status using the owning buffer's directory.
- Bind `C-x b` to the new `switch-session` command (open buffers), `C-x C-f` to `sessions` (saved catalog), and `C-x k` to `close-session`. Keep `C-x C-b` as a catalog shortcut. Apply user overrides after these defaults, including explicit bindings to `sessions` and disabled chords.
- Give the picker an open-buffer view and a saved-session view. Open buffers are available offline and during turns. Switching an open buffer is local and immediate. Show directory, title and activity or pending attention so the user can find a background question without losing focus. Keep keyboard navigation and Enter selection. Allow switching away from an interaction and returning to its unsubmitted answers.
- Keep directory/all-directory filtering, pagination and capability checks in the saved catalog. Key list responses by query and cursor. Load a selected entry using its directory, or request the directory if absent and ambiguous. Select an already attached remote ID directly. Coalesce duplicate pending loads. Prefer v1 load, fall back to negotiated v1 resume with an empty initial transcript, and request full replay for v2 resume. Stage the v2 replay boundary and current foreground snapshot through successful response. Commit a successful open to the manager even if focus moved in the meantime. Select it only if its original navigation request is still current.
- Close an idle buffer after checking for outstanding submissions, questions and settings operations. On a supported remote close, keep routing while pending, disable new commands for that buffer and remove it on success or an already-absent response. Retain it on failure. If remote close is unavailable or the buffer is disconnected, remove the idle buffer locally. Release its view state and routes. In per-session mode also stop and reap its dedicated child. On a shared connection the agent may retain resources. Remember locally detached remote IDs for this generation, discard their notifications even during an unrelated open, and reject requests for those IDs with the applicable cancellation or error reply. An explicit reopen of that ID transfers routing to the load transaction and restores detached routing if load fails. Closing has no effect on saved history. Confirm loss of unsent input. After closing the selected buffer, select the most recently visited remaining buffer or show the empty welcome view. Closing a background buffer preserves focus. Reserve saved-history deletion for an explicit confirmed catalog action. Require closing an open target before deleting it.

## Connection-wide operations

Scope disruptive operations to the affected connection. Dedicated children serving other buffers keep running. Restart, terminal sign-in reconnect and logout must check every session attached to that connection for active work or pending interactions. Refuse a disruptive operation while any such owner is busy and identify it. Serialize this check with command admission and suspend new operations during the transition. Authentication interactions belonging to the reconnect operation itself may complete. Validate the replacement preset before stopping the child. Preserve ordinary protocol diagnostics and drain the old generation before publishing disconnection.

On restart, retain every buffer, transcript, draft, and uncertain submission locally. Reopen the invoking buffer on the new connection. Mark the other buffers from the stopped connection disconnected and offer explicit reopen using their original ID and directory. Replace transcript state atomically on successful replay, retain local history on v1 resume without replay, and keep the detached buffer readable if reopening fails. For `restart-agent new`, create a fresh buffer. Carry the startup preset name alongside the resolved command. An exact name match permits reopen even after changes to the executable, arguments, environment or MCP settings. For an explicit command, retain the original argument vector and use it as the identity. Require a new session for a different identity. Apply a changed connection mode to newly started children. Choose a compatible live shared connection or allocate a new child when manually reopening a detached buffer. Never resubmit turns automatically.

## Implementation phases

Implement these phases in order on the design branch. Each phase ends with a working executable and a focused commit. Before moving on, build the executable and test targets, run the full CTest suite with `ctest --test-dir <build-dir> --output-on-failure`, and satisfy the phase-specific exit conditions below. Configure with Python available and verify with `ctest -N` that the PTY tests are registered. Record the commands, results and any unverified agent behavior. A mock agent can establish Mitten's routing and lifecycle behavior even when a real agent schedules turns serially.

### 1. Extract connection and session ownership

Start with a clean build and record the existing CTest baseline. Split negotiation, RPC correlation and child lifetime from turn state, settings, questions and transcript accumulation. Keep one session through the existing TUI entry points. Move transcript content into the core and leave wrapping, scrolling and FTXUI elements in the view.

**Exit condition.** A headless test feeds v1 and v2 conversations and obtains the transcript, pending questions and final status without a render call or an FTXUI dependency. Existing negotiation, fallback, prompt acknowledgement, settings, transcript presentation and transport final-drain tests pass. Opening and prompting through the TUI still use the extracted components.

### 2. Run the single session independently of the terminal

Introduce the manager executor, local handles, connection generations, targeted commands and revisioned snapshots. Move transport draining and protocol updates onto the executor. Migrate the existing TUI to this interface while it still displays one session. Make terminal handoff and shutdown safe for queued callbacks.

**Exit condition.** Pause the UI subscriber, deliver a turn completion and a question, and observe both in manager state before resuming the subscriber. On resume, its snapshot contains both changes exactly once. Complete a frame immediately before EOF and verify that the transcript includes it before disconnect. Exercise shutdown with a notification pending. The existing editor and pager PTY tests pass.

### 3. Route concurrent sessions on one connection

Implement manager new/load transactions and the per-generation routing tables. Parameterize the existing ACP fixtures by remote session and RPC ID. Drive the manager directly so test scheduling is independent of focus. Keep the multi-buffer commands internal until the lifecycle checks in phase 4 pass.

**Exit condition.** Open A and B in different directories on one initialized mock child. Hold both turns outstanding, reverse their response order, reuse a tool ID across sessions, and assert each session's transcript, settings, activity and status. Answer a background question and verify the exact outbound RPC ID and connection. Cover request-scoped elicitation, duplicate load, replay before open success, replay overflow and load failure while A receives updates. A failed open leaves A intact. Verify v1 resume without replay and v2 resume with a running foreground snapshot.

### 4. Complete shared-connection close and recovery

Implement remote close, local detach, detached-ID routing, explicit reopen, and saved-history deletion guards. Carry preset identity through startup and serialize restart, login reconnect and logout with command admission. Preserve readable buffers and uncertain submissions across loss of the connection.

**Exit condition.** Manager tests cover successful, already-absent and failed remote close, local close without capability, a late request after detach, and explicit reopen of that ID. Active work or a pending question on B blocks a disruptive action from A. With both idle, restart from A after changing a same-name preset: only A reopens automatically, B retains its history and can reopen explicitly. A failed preset reload leaves the original child usable. Old-generation frames cannot alter either buffer, and disconnect never retransmits an uncertain prompt.

### 5. Expose the shared-process workflow in the TUI

Add directory-aware new-session, the open-buffer and saved-session pickers, close and manual reopen. Bind the agreed chords and preserve keybinding overrides. Store editable UI state by handle and target delayed editor, Git and navigation completions by handle and operation. Show background attention in the open-buffer picker.

**Exit condition.** A PTY scenario starts A, opens B in a directory containing spaces while A runs, drafts text in B, switches back to answer A, then returns to B with its draft and attachments intact. Check the mock's observed directory, submitted content and reply ID as well as the displayed status. Exercise all picker chords, an override, a disabled chord, unsent-input close confirmation and the last-buffer welcome screen. Switching during a load or resolving a stale question preserves the current focus and sends no reply to the wrong session. Extend the external-editor scenario to cover a background completion during handoff.

### 6. Support one child per session

Implement preset parsing and validation for `connection-mode`. Reuse the connection and manager paths for dedicated children, temporary catalog connections, and manual reopen after a mode change. Scope failure, authentication, restart and process cleanup to the affected connection. Serialize protocol log writes across children.

**Exit condition.** With a mock that accepts one session per child, two distinct child PIDs have concurrent outstanding turns in distinct directories. Restart or terminate A's child while B works and observe B complete. Failed open, catalog-only browsing, successful close and quit reap their respective children. Verify catalog deduplication, complete log records, default shared mode, rejection of an invalid mode and absence of automatic cross-mode retries.

### 7. Verify the complete workflow and update the guides

Run the two-directory workflow through the built executable for ACP v1 and v2 in both connection modes. Use mock synchronization points to establish overlapping work and explicit completion before assertions. Exercise startup with a preset, an explicit command and `--resume`. Update the design and usage guides with commands, configuration, detach behavior and restart scope.

**Exit condition.** All four protocol/mode combinations pass the PTY workflow, the full suite passes from a fresh test-enabled build, and documented commands and examples match the executable. Record real-agent smoke results separately when available, including the agent, protocol and observed concurrency. The final report identifies which checks used mocks and which used real agents.

## Verification results

A clean Ninja build on macOS used Python 3 and the cached FetchContent
sources. The commands below built the executable and test targets, checked
PTY registration, and ran the full suite.

```sh
cmake -S . -B cmake-build-multi-session-final -G Ninja -DBUILD_TESTING=ON \
  -DPython3_EXECUTABLE=/usr/bin/python3 \
  -DFETCHCONTENT_SOURCE_DIR_FTXUI="$PWD/build/_deps/ftxui-src" \
  -DFETCHCONTENT_SOURCE_DIR_GLAZE="$PWD/build/_deps/glaze-src" \
  -DFETCHCONTENT_SOURCE_DIR_CLI20="$PWD/build/_deps/cli20-src" \
  -DFETCHCONTENT_SOURCE_DIR_GOOGLETEST="$PWD/build/_deps/googletest-src"
cmake --build cmake-build-multi-session-final --parallel 8
ctest --test-dir cmake-build-multi-session-final -N
ctest --test-dir cmake-build-multi-session-final --output-on-failure
```

All 221 tests passed, including 15 PTY tests. The matrix scenarios use mock
agents that wait on explicit release signals. They check the working
directories, child identity, simultaneous outstanding prompts, attachment
URI, answer ID, and completion in both buffers. The v2 scenarios also
check that switching buffers preserves unfinished form input.

| ACP version | Shared child | Child per session |
| --- | --- | --- |
| v1 | Explicit command | Named preset |
| v2 | Named preset with `--resume` | Named preset with `--resume` |

A separate smoke run used `codex-acp` 2.8.0 in shared mode. ACP v1 and v2
each opened two directories, had two submissions outstanding at the same
time, and settled both without a protocol error. The run measured ACP
submission and completion order. It did not measure the agent's internal
execution schedule or exercise interactive authentication.
