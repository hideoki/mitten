# Concurrent sessions in Mitten

Design proposal for review. A user can start a turn in directory A, open a conversation in directory B, and answer a question from A while B continues running. Each conversation has an explicit owner throughout its lifetime, including periods when the terminal is displaying an editor, a picker, or another conversation.

## Ownership and execution

Use one agent connection for the selected startup preset. Multiple sessions share initialization, authentication and the child process. This permits interleaved turns and keeps agent resource usage independent of the number of idle buffers. Actual simultaneous execution depends on the agent. Surface an agent's rejection of a second open or turn on the requesting operation.

| Owner | State and operations |
| --- | --- |
| StdioTransport | Child lifetime, framed input and output queues, backpressure, protocol log and final drain. |
| AgentConnection | Initialize and negotiate once per child, manage auth and capabilities, allocate RPC IDs, correlate responses, decode version-specific messages and route them. Own the transport. |
| Session | Working directory, effective session settings, turn and cancellation state, submissions with uncertain delivery, transcript content, activities, plan, usage, pending questions and response validation. Apply protocol events and initiate targeted operations. |
| SessionManager | Own the connection and open sessions. Reserve opens, register routes, manage close and disconnect, serialize commands with received events and publish changes to subscribers. |
| TUI | Select a local session handle, render snapshots and submit commands. Keep drafts, queued attachments, cursor, scroll, selection and unfinished form input per handle. Own terminal handoff, key sequences, spinner and Git branch lookups. |

Run the manager on a single executor independent of FTXUI. Enqueue UI commands and transport wakeups there. Drain frames in wire order, including complete frames preceding EOF. Process bounded batches so a busy stream cannot starve commands. Publish immutable session snapshots or ordered deltas with session handles and revisions. Coalesce repaint notifications, retaining the latest state and all transcript entries. When the UI resumes after terminal handoff it can read the latest revision. Only the manager executor mutates protocol state. On shutdown detach the UI subscriber, stop accepting commands, drain and reap the child and join workers before destroying callback targets.

A command captures its target when the user invokes it. The manager checks the session's current lifecycle, capabilities and, for a question, its exact request token before sending. It returns acceptance or failure to that target. A delayed editor, picker or branch lookup also captures its handle and operation token. Closing a view, rendering it or switching focus has no protocol side effects. Preserve newer draft edits if submission or editor completion arrives late.

## Addressing and routing

Assign a monotonically allocated local handle before sending an open request. Keep it stable across attachment to a remote ID and across an explicit reopen after disconnect. Scope each remote ID and pending RPC to the connection generation. A replacement child gets a fresh generation even when it selects the same ACP version.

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
- Give the picker an open-buffer view and a saved-session view. Open buffers are available offline and during turns. Switching an open buffer is local and immediate. Show directory, title and activity or pending attention so the user can find a background question without losing focus. Keep keyboard navigation and Enter selection. Allow switching away from an interaction and returning to its unsubmitted answers.
- Keep directory/all-directory filtering, pagination and capability checks in the saved catalog. Key list responses by query and cursor. Load a selected entry using its directory, or request the directory if absent and ambiguous. Select an already attached remote ID directly. Coalesce duplicate pending loads. Prefer v1 load, fall back to negotiated v1 resume with an empty initial transcript, and request full replay for v2 resume. Stage the v2 replay boundary and current foreground snapshot through successful response. Commit a successful open to the manager even if focus moved in the meantime. Select it only if its original navigation request is still current.
- Close an idle buffer after checking for outstanding submissions, questions and settings operations. On a supported remote close, keep routing while pending, disable new commands for that buffer and remove it on success or an already-absent response. Retain it on failure. A disconnected buffer can be closed locally. Confirm loss of unsent input. After closing the selected buffer, select the most recently visited remaining buffer or show the empty welcome view. Closing a background buffer preserves focus. Reserve saved-history deletion for an explicit confirmed catalog action. Require closing an open target before deleting it.

## Connection-wide operations

Restart, terminal sign-in reconnect and logout must check every attached session for active work or pending interactions. Refuse a disruptive operation while any such owner is busy and identify it. Serialize this check with command admission and suspend new operations during the transition. Authentication interactions belonging to the reconnect operation itself may complete. Validate the replacement preset before stopping the child. Preserve ordinary protocol diagnostics and drain the old generation before publishing disconnection.

Proposed minimal restart policy: retain every buffer, transcript, draft, and uncertain submission locally. Reopen the invoking buffer on the new connection. Mark the others disconnected and offer explicit reopen using their original ID and directory. Replace transcript state atomically on successful replay, retain local history on v1 resume without replay, and keep the detached buffer readable if reopening fails. For `restart-agent new`, create a fresh buffer. If a reloaded preset selects a different agent identity, require an explicit new session rather than sending old IDs to that agent. Never resubmit turns automatically.

## Decisions for review

| Decision | Proposed starting point and consequence |
| --- | --- |
| Must agents that allow only one live session also support parallel work? | Start with shared-process multiplexing. A process-per-session fallback would require separate authentication, process budgets and restart scope. Decide after testing representative agents. |
| Which picker opens first? | Bind the existing C-x b action to open buffers and provide a saved-catalog command plus a picker toggle. Decide whether the named sessions command and existing custom bindings should retain their saved-catalog meaning. |
| What does close do without remote close support? | Offer local detach for idle sessions and explain that the agent may retain resources. Decide whether to allow this on a live shared connection and how to handle subsequent agent questions for a detached ID. |
| How much should restart restore? | Approve selective reopen above or request reopening all buffers. The latter needs partial-failure reporting and a policy for agents limiting live sessions. Define preset identity for reopen when command, arguments or environment change. |

## Implementation sequence and acceptance

1. Extract a connection and a headless session from the current ACP client with one buffer. Move transcript accumulation out of TUI updates. Preserve version negotiation, fallback, queue limits and final-frame ordering under the existing tests.
2. Introduce the manager executor, route table and open transactions. Drive two directories through a mock agent with crossed response order, colliding session-local tool IDs, early replay, a failed open, and a background permission or request-scoped form. Verify the exact outbound target and response ID. Exercise late frames from a previous generation.
3. Bind FTXUI to snapshots and targeted commands. In a PTY, run A, open B, edit its draft, return to answer A, and verify both transcripts and directories. Hold the external editor open while the mock completes a turn and check that the manager advances before the editor exits.
4. Exercise close failure, last-buffer close, duplicate load, stale question answers, restart blocked by background work, and selective recovery after disconnect. Cover v1 resume without replay and v2 running state after replay. Update the current design and usage guides when the behavior ships.
