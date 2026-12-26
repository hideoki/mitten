# Session lifecycle and routing

[Architecture](architecture.md) ·
[Session behavior](specification.md#sessions-and-recovery) ·
[Work with sessions](../user/usage.md#work-with-sessions)

## Buffers and connections

This reference describes session identities, lifecycle transitions, operation
guards, routing, and recovery. See [ACP v2 preview](acp-v2.md) for v2 wire
behavior.

An **agent identity** is the preset name or the original explicit argument
vector. A **connection generation** identifies one child lifetime within
the Mitten process. A **remote session ID** identifies an agent conversation.
A **local handle** identifies the local buffer across connection replacement.
A command target pairs its handle with the current generation. The manager's
buffer record owns a Session and shares its connection record; the TUI owns
the corresponding view. A catalog-only connection need not attach a
conversation.

A buffer has a stable local handle and a working directory. Attaching or
reopening it binds the handle to a remote session ID on a specific connection
generation. A replacement child receives a new generation, even when it
serves the same remote session. The handle keeps the draft, attachments,
scroll position, and view state associated with the local buffer.

```mermaid
flowchart LR
    subgraph Shared["Shared mode"]
        A["Buffer A"] --> G1["Generation 1"]
        B["Buffer B"] --> G1
        G1 --> C1["Agent child"]
    end

    subgraph Dedicated["Per-session mode"]
        C["Buffer C"] --> G2["Generation 2"]
        D["Buffer D"] --> G3["Generation 3"]
        G2 --> C2["Agent child"]
        G3 --> C3["Agent child"]
    end
```

In `shared` mode, the default, conversations on a connection share
initialization and authentication. Several turns can be outstanding.
The agent decides how to schedule them. In `per-session` mode, each
conversation gets an independently initialized child. Mitten selects
the mode from the preset. The agent must be able to reopen saved history
from a fresh process to use it in a new dedicated child.
[Connection selection](../../src/session_manager_lifecycle.cpp),
[Preset option](../user/configuration.md#connection-mode).

Relative attachment and file-link paths, editor launches, and Git lookups
use the owning buffer's directory. Creating a session in another directory
passes that directory to the agent and leaves the Mitten process directory
stable. A failed saved-session load keeps its own target ID and directory for
restart.
[Buffer navigation](../../src/tui_sessions.cpp),
[Restart and reopen](../../src/session_manager_lifecycle.cpp).

## Session states and transitions

The table describes the states published by `Session`. A connection can
have several buffers in different states. Open reservations, connection
transitions, and pending catalog requests track work outside this state
enumeration.

| State | Entry and exit |
| --- | --- |
| `Starting` | A buffer is reserved or a child is initializing. After negotiation, Mitten can open a new or saved session or enter `Closed` for a catalog-only context. An ACP v2 fallback starts a fresh child with ACP v1. Initialization failure leads to `Failed`. |
| `ReviewingRoots` | The opening buffer is looking up or waiting for confirmation of a saved session's workspace roots. |
| `LoadingOptions` | A new session with preset agent settings waits for `session/options` before `session/new`. A valid reply or a method-not-found error enters `CreatingSession`. Other failures follow the open failure rules below. |
| `CreatingSession` | Starts with `session/new`. A valid reply establishes the remote ID and enters `Ready`. Creation failure follows the open failure rules below. |
| `LoadingSession` | Starts with `session/load` or `session/resume`. The buffer adopts the session only after a valid reply and the replay required by the negotiated protocol. Load failure follows the open failure rules below. |
| `Ready` | An attached session can accept a new turn when the applicable guards pass. See [operation eligibility](#operation-eligibility) for pending work and connection guards. |
| `Running` | A v1 prompt is outstanding, or v2 work or a submission is outstanding. Follow-up prompts are possible on v2. A turn finishes under the rules below. A cancel request can enter `Cancelling`. |
| `Cancelling` | Mitten sends `session/cancel` to request an end to foreground work. The session settles when the v1 reply arrives or v2 foreground state and pending submissions settle. The cancellation timer can flag an unresponsive agent while the session is still cancelling. |
| `AuthenticationRequired` | A supported v1 operation reports that sign-in is required. An affected open retains its target and reservation. Agent sign-in enters `Authenticating`. A successful terminal sign-in starts a replacement child. |
| `Authenticating` | A v1 `authenticate` request is in flight. Success retries an open blocked by sign-in or restores idle state. Failure returns to `AuthenticationRequired` when sign-in was required, or restores the previous idle state for optional sign-in. |
| `LoggingOut` | A capability-gated `logout` request reserves the connection. Its response releases that reservation and restores idle state. |
| `SettingConfig` | A [configuration request](#change-configuration) is in flight while no turn is active. Its response restores idle state, and new foreground work enters `Running`. Initial preset settings can repeat this step before accepting a prompt. |
| `ClosingSession` | A capable agent is closing an idle session. Success or an already-absent session clears the binding and lets the manager remove the buffer. A rejected close keeps the buffer. |
| `DeletingSession` | The catalog asked a capable agent to delete saved history. The result returns to the prior idle state and updates the catalog on success or an already-absent session. Deleting the context's own remote session clears its binding. |
| `Closed` | There is no attached remote session in this context. A catalog-only child uses this state after initialization and can still list sessions when supported. |
| `Failed` | Setup, transport, or protocol handling failed. Depending on the saved target and agent capabilities, the user can reopen the saved session, restart the child, or start a new session. |

### Operation eligibility

A ready session can still have pending interactions or reported background
work. Check eligibility for the specific operation.

| Concept | Meaning |
| --- | --- |
| `acp::SessionState` | Local lifecycle state shared by the session and its published snapshots. Use it with the operation's other guards. |
| V2 foreground state and pending insertions | Agent-reported work and client-tracked submissions determine turn progress. See [v2 prompt delivery](acp-v2.md#deliver-a-prompt-and-follow-foreground-work). |
| `Session::can_set_config()` | Accepts `Ready`, `Running`, and `Cancelling` when no configuration request or initial setting is pending. |
| `Session::can_submit()` | Requires no pending initial settings. It accepts `Ready` in both versions and also accepts `Running` or `Cancelling` in v2. |
| `Session::can_cancel()` | Allows cancellation of a running turn and, in v2, further cancellation when new work or uncancelled submissions remain while cancelling. |
| `Session::has_pending_work()` | Checks one session for pending permissions, elicitations, submissions, configuration requests, initial settings, reported background work, and activity cancellations. It also treats states other than `Ready`, `Closed`, `Failed`, and `AuthenticationRequired` as pending work. |
| Stopped child | Tracked separately from the session state. Snapshots disable submit and cancel while stopped. |
| Connection transition and open reservation | Manager guards protect terminal sign-in, logout, and opens. Disruptive operations check pending work and competing opens across the affected connection. |

Use snapshots to present the available actions in the TUI and named manager
operations to apply the guards on the executor.

[Session predicates](../../src/acp_session.cpp) ·
[Turn predicates](../../src/acp_turn.cpp) ·
[Snapshot](../../src/session_manager_publication.cpp) ·
[Manager guards](../../src/session_manager_impl.hpp) ·
[Connection-wide work checks](../../src/session_manager_lifecycle.cpp)

In ACP v1, the prompt RPC reply settles the turn, including a cancellation
or a prompt error. In ACP v2, the prompt reply acknowledges insertion and
the agent publishes foreground work in `state_update`. Pending insertions
and foreground state both affect when the client returns to `Ready`.
Background work can outlive that state and still block connection-wide
operations. Permission requests and elicitation have their own identities
and can coexist with lifecycle states. See [ACP v2 prompts and
activity](acp-v2.md#deliver-a-prompt-and-follow-foreground-work).

A rejected first open fails its buffer. A failed reopen preserves the
existing transcript and saved target. When switching on a context that
already has a usable session, a failed open restores that session and
discards staged updates. A queued or abandoned open cannot claim the
remote ID from a late response. The manager consumes the response to
release the shared opening slot when necessary.

Unrecognized notifications and replies with no matching pending ID leave
session state unchanged. See [routing](#route-wire-messages) for unowned
requests and [ACP v2 negotiation](acp-v2.md#negotiate-a-connection)
for malformed responses on a v2 connection.

[State enumeration](../../src/session_types.hpp),
[Shared transitions](../../src/acp_session.cpp),
[ACP v1 transitions](../../src/acp_v1.cpp),
[ACP v2 replay and turn state](../../src/acp_v2.cpp),
[Generation and message validation](../../src/agent_connection.cpp).

### Change configuration

`session/set_config_option` has its own pending ID, so it can run beside a
turn in both ACP versions. Each session has at most one such request. The
session stays in `Running` or `Cancelling` while the turn is active. If the
turn settles first, the session enters `SettingConfig` until the response
arrives, then publishes the turn's idle status.

Options change only when a response or `config_option_update` reports them.
An error, invalid response, or timeout keeps the last confirmed options and
does not end the turn or the connection. The agent may still have applied the
change, so Mitten sends the next request even if it matches the displayed
value. An authentication-required error enters `AuthenticationRequired` only
when the session is idle. Mitten does not send the legacy v1
`session/set_mode` request.

[Configuration requests](../../src/acp_session_config.cpp)

## Session state ownership

`acp::Session` groups its private fields by lifetime, so a setup,
disconnect, reopen, or close path can tell which state survives. The table
lists each group's main reset rule and the fields that are exceptions to it.

| Group | Contents | Reset and retention |
| --- | --- | --- |
| Binding and setup inputs | Connection, handle, directory, options, preset and system prompt selection, effective system prompt | Survive every reset. A reopen or `bind_connection` replaces them. A successful open records the effective prompt for restart and terminal sign-in. |
| Uncertain submissions | Unanswered prompts | Survive disconnects and connection replacement until the manager takes them or the user retries one. |
| Lifecycle | State, status, the single outstanding lifecycle RPC, the deletion target, closed, restoring, and setup retry flags | Each transition sets them. Session close and deletion use the lifecycle RPC; the deletion target is cleared when the response arrives or sign-in interrupts it. A disconnect clears the outstanding RPC. |
| Open transaction | Load target, workspace root lookup, staged early updates, options review | A commit, rejection, or disconnect discards staged updates. A failed reopen keeps the load target for restart. |
| Attached session data | Remote ID, metadata, commands, configuration, initial settings, plans, context usage, cost | `clear_session_data` resets all but the remote ID when the attached remote session changes or closes. Only an open commit, a successful close or deletion of the attached session, or a non-restoring terminal sign-in reconnect replaces or clears the remote ID, so the old ID and metadata stay available during a restoring or rejected open. A disconnect clears only the pending initial settings. |
| Turn execution | V2 foreground state and submissions, the v1 prompt, turn tools, activities, background work, turn timing | `clear_turn_state` resets them with the session data; a restoring reopen keeps turn timing. A disconnect settles outstanding submissions as uncertain, clears background work and pending activity cancellations, finishes turn timing, and keeps the last foreground state. The completed-turn counter is never reset. |
| Interactions | Pending permissions, elicitations, accepted URL elicitations | Answered or cancelled one by one during normal work. A disconnect reports recorded questions as interrupted, then `clear_interactions` drops them; a terminal sign-in reconnect drops them too. Sequence counters never reset, so a stale answer cannot match a newer question. |
| Side requests | Catalog query and reply, title requests and changes, the configuration request | Run beside lifecycle work and do not use the lifecycle RPC. A disconnect clears the catalog query and configuration request and reports pending titles as uncertain failures. Title requests are connection-scoped and move with the handle when another session takes it over on the same connection. |
| Manager hand-off | Completed deletion | The manager takes it after a successful or already-absent deletion. |
| Transcript output | Transcript epoch and unread events | `clear_transcript` starts a new epoch when a different session or a replay replaces the history. |

[Field groups](../../src/acp_session.hpp) ·
[Reset helpers](../../src/acp_session.cpp)

## Route wire messages

Routing is scoped to the connection generation. Request IDs keep their
JSON type, and inbound requests and outbound calls have separate tables.

| Incoming message | Owner lookup |
| --- | --- |
| RPC response | Consume the outbound entry for its ID and use the recorded handle and method. |
| `session/update` | Look up the attached remote session ID. For ACP v2, a known subagent can route to its parent when it has no direct route. An unmatched update can be staged by the current open. |
| Session-scoped request | Look up an attached session or the known remote ID of the session being loaded. |
| Request-scoped `elicitation/create` | Look up the parent outbound RPC by `requestId`. This includes catalog and open operations. |
| `$/cancel_request` | Look up the agent's inbound request ID and withdraw that interaction. |
| `elicitation/complete` | Find the session that owns the accepted URL elicitation ID. |
| Transport disconnect | Clear routes for the generation and publish the failure to its buffers. |

A recognized request with no matching owner receives a protocol error.
Notifications for locally detached IDs are discarded. Replies from the UI
must match both the buffer's current generation and the interaction sequence.
A catalog question can be displayed while a turn question on the same child
is still waiting. The two answers retain their own request IDs.

The executor normally routes complete queued frames before applying a worker
disconnect report. After a fatal protocol decoding error it stops routing that
generation immediately. The failure remains classified as `Protocol` even if
the same receive batch reports EOF.
[Message routing](../../src/session_manager_routing.cpp),
[Interaction validation](../../src/session_manager_lifecycle.cpp),
[Catalog view](../../src/tui_catalog.cpp).

## Prompt and interaction flow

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
[Prompt and interaction state](../../src/acp_turn.cpp),
[URL review](../../src/tui_form.cpp), [Catalog interactions](../../src/tui_catalog.cpp).

## Interaction safety

These requirements apply to agent-initiated permissions and questions in
both ACP versions.

- Preserve inbound request identity and scope through routing, display,
  selection, response, withdrawal, and disconnect. Validate the local
  handle, connection generation, and interaction sequence on the executor.
- Require an explicit choice for approval. Never apply an input intended
  for a withdrawn or replaced interaction to a new request.
- Provide enough context for the user to review the request and the choice
  they confirm. Reject or cancel malformed approval subjects so the user
  cannot approve a request based on stale data.
- Keep the original interaction pending until its response is accepted
  by the transport or the connection is consistently failed. Never
  silently reuse or retry an old approval on another generation.

### Permission confirmation

Both ACP versions require the current permission request and highlighted
choice to appear in the active buffer before Enter can confirm. Approval
requires the entire request subject to have been displayed. The TUI
checks the rendered buffer, generation, request sequence, terminal size,
detail mode, choice, and scroll position. The executor checks the target
and sequence again before responding.

A choice that fits in the pane must be highlighted in full. For a taller
choice, Mitten tracks which highlighted rows have appeared while the same
request, choice, and layout are visible. Enter requires every row to have
appeared and part of the highlight to be in view. Resizing, switching
buffers, changing the detail view, or obscuring the permission view resets
the review. Changing the selection resets the choice review. The pane quotes
structured commands, working directories, and paths, with visible escapes
for control characters and literal backslashes.
[TUI input](../../src/tui_input.cpp) · [TUI permission rendering](../../src/tui_render.cpp) ·
[ACP v2 permission subjects and outcomes](acp-v2.md#review-permission-requests)

### Form confirmation

Enter confirms Submit answer or Decline once the selected action has
appeared in the active form at the current terminal size. The TUI checks
the rendered buffer, generation, and request sequence. Changing the
selection or scrolling invalidates confirmation until the action appears
again. Editing a value requires moving focus off the action, which also
invalidates confirmation. Escape and `C-c` can cancel a displayed form
regardless of the selected action or scroll position.
[Form editor](../../src/tui_form_editor.cpp) · [TUI input](../../src/tui_input.cpp)

### URL confirmation

Opening a URL requires Mitten to show every row of the current review before
accepting `o`. Scrolling counts only the rows that appear during rendering.
A change to the review layout or terminal dimensions resets this coverage.
The user can decline or cancel as soon as the request is visible.
[URL review](../../src/tui_form.cpp) · [Review coverage](../../src/tui_rows.cpp) ·
[URL review PTY test](../../tests/tui_url_review_test.py)

### Interaction history

The session publishes a start event for a session-scoped permission, form, or
URL request. A resolution updates the same entry using the interaction kind
and sequence. Sequences survive connection changes within a buffer.
An agent withdrawal, cancellation, and interruption have distinct outcomes.
Validation failures leave the interaction pending. Mitten records a selected
option or an answer after the transport accepts the required reply for
delivery. Acceptance by the send queue does not confirm receipt by the agent.

Buffer switches and reconnects that retain the transcript preserve these
entries. A successful replay that replaces the transcript discards the
previous local entries. ACP v1 load and ACP v2 replay currently provide no
structured history of prior decisions or answers to reconstruct those entries.
An agent can reissue a permission during reopen. In ACP v2, the client stages
that request with surrounding updates and records it when the resume commits.
Request-scoped elicitation stays with its parent operation, including setup
and catalog queries.

History redacts form values marked `writeOnly` or identified as sensitive
by the field name, label, or format. URL entries retain the host only. The
transcript adds no persistent store and uses the existing opt-in protocol log
configuration. [Protocol log](diagnostics.md#protocol-log)

### Reply delivery failures

The connection records the first failure to enqueue a required JSON-RPC
reply, including permission outcomes, elicitation answers, and errors
returned to agent requests. The diagnostic distinguishes a full send queue,
a closed transport, a frame beyond the size limit, and an encoding error.
The executor stops dispatching for that generation, clears its RPC and
session routes, disconnects its buffers, and stops the child. This policy
also applies to transient queue saturation. Independent connections can
continue. Each approval belongs to its original generation. Reopening a
buffer lets the agent establish new interactions.

A rejected outbound turn or activity cancellation leaves the corresponding
work pending. If a v1 turn cancellation is queued but a required interaction
reply fails, the reply failure retires the generation.
[Connection sends](../../src/agent_connection.hpp) · [Executor](../../src/session_manager_executor.cpp) ·
[Interaction response routing](../../src/session_manager_lifecycle.cpp)

## Open and restore a buffer

### Workspace roots and system prompts

A new session uses the preset's additional workspace roots unless the open
supplies an explicit list, which can be empty. The manager keeps the list
with the buffer for connection recovery. A capable agent receives the full
list when Mitten knows it.

When the switcher or catalog opens a saved session directly, it uses the
reported roots or an empty list. The options form lets the user supply a
different list. If an open reaches the session with unknown roots, as can
happen with `--resume`, an agent that supports both roots and listing can
supply them in up to three `session/list` pages. If the agent supports roots
and the list is still unknown, the session enters `ReviewingRoots` and waits
for the user to confirm a list before sending `session/load` or `session/resume`.

For a session open, the manager carries the preset prompt, omission, or
explicitly selected snippet to the session along with the roots. After ACP
negotiation and before the open request, the session expands the snippet
against the target directory, agent and preset names, and settings already
known for that session. Automatic preset expansion requires no user fields.
Expansion errors or missing capabilities for a nonempty prompt or root list
fail setup before the session request. A successful open records the
effective prompt in memory for connection restart and terminal sign-in.
An explicit reopen resolves the preset again unless the operation supplies
an override. See [ACP capabilities](specification.md#acp-support) and the
[options form](../user/usage.md#set-session-options).

### Open reservation and replay

At startup, `main` passes the resolved command, settings, startup directory,
and optional saved-session ID to the TUI. Ordinary startup initializes a catalog connection without opening a conversation. The first explicit open can reuse that process in either connection mode. Direct resume and initial-prompt startup bypass the switcher. These and later opens use the same
manager reservation and setup mechanism. The manager reserves a saved session
before child initialization and keeps that reservation through authentication
and replay.
A duplicate catalog open can select the existing handle. Restart and manual
reopen check for a competing reservation before they change connections.
Saved identity checks use the agent identity, remote ID, and directory where
needed.

Creating a session never waits for a settings review. When the preset has
[agent settings](../user/configuration.md#initial-agent-settings), creation
uses the unstable ACP session setup schema. It checks the negotiated
`sessionCapabilities.options` (v1) or `capabilities.session.options` (v2).
The client requests `session/options` with the working directory and
applicable additional directories, then sends the preset values as
`configOptions` on `session/new`, model settings first. Both requests belong
to one open handshake, so the shared open reservation covers them and other
opens on the connection queue behind it.
The new session's reported configuration is authoritative. Mitten reports missing
or mismatched values without sending them again.
Without preset settings or the capability, or after a method-not-found reply,
`session/new` carries no settings and the session applies the preset values to
its live settings. Other errors remain visible for recovery. Once the session
is ready, `session-settings` changes it through `session/set_config_option`,
before or after the first prompt.
Failed buffers retain their diagnostics and restart target.

Each connection has one active open handshake. Sessions already attached
keep receiving their messages while a new open waits. The opening session
stages early updates within the [replay limits](specification.md#timeouts-and-resource-limits).
A load accepts staged updates only for the requested ID.
For a new session, the successful reply establishes which staged updates
belong to it.

```mermaid
sequenceDiagram
    participant UI as TUI
    participant M as SessionManager
    participant P as ACP agent

    UI->>M: Open saved session B
    M->>M: Reserve a handle and the saved identity
    M->>P: Load or resume B
    P-->>M: Update for attached session A
    M-->>UI: Publish A's update
    P-->>M: Early updates for B
    M->>M: Stage B's updates
    alt Valid response and required replay
        P-->>M: Open succeeds
        M->>M: Apply staged events and attach B
        M-->>UI: Publish B's snapshot and transcript
    else Failure or incomplete replay
        M->>M: Discard staged events and cancel open interactions
        M-->>UI: Publish B's failure
    end
```

If a shared open is abandoned while its RPC is still outstanding, the
manager can retain the opening slot until that reply is consumed. This lets
it release the slot and start the next queued open without adopting the late
history. If an authentication-required response has already settled the RPC,
closing the buffer releases the slot immediately. A connection failure
settles its queued opens.

ACP v1 prefers `session/load` for replay and falls back to negotiated
`session/resume`. A v1 reopen without replay keeps the local transcript.
ACP v2 [validates full replay](acp-v2.md#restore-history-and-live-state)
before replacing the transcript. A delayed successful open is available in
the switcher. The TUI focuses it only if the original navigation is still
current.
[Open queue](../../src/session_manager_lifecycle.cpp),
[Routing](../../src/session_manager_routing.cpp),
[Staging and failure cleanup](../../src/acp_session.cpp),
[Buffer focus](../../src/tui_sessions.cpp).

## Browse or close sessions

The saved catalog prefers the invoking connection. It can reuse another
live connection for the same agent or start a temporary catalog-only child.
The picker tracks the current query, directory filter, and opaque cursor.
Dismissing the catalog abandons its pending query on the client. Mitten
forgets the outbound RPC, cancels associated elicitations, and ignores a
late list reply. A temporary catalog-only child is reaped. A pending list
operation has its own state, so a conversation can continue independently.

Closing requires the buffer to have no pending work. The TUI confirms
discarding a draft or attachments and locks edits during a remote close.
Mitten removes the buffer after a successful or already-absent response.
A rejected close leaves it open. When remote close is unavailable or the
session is disconnected, Mitten removes the local buffer and reaps its
dedicated child, if any. An active shared child can remain available
after its last conversation buffer closes.

On a live shared connection, local detach records the remote ID so later
messages for it cannot reach another buffer or enter an unrelated replay.
An explicit load can reclaim that ID. A failed load restores detached
routing. Deleting saved history is a separate catalog operation, gated by
the agent capability and rejected while the saved session is open or
reserved.

Renaming sends `session/set_title` through the buffer attached to the
session, or through the catalog connection for the same agent when the
target is saved or its buffer cannot send. The request has its own pending
ID table, so it can run during a turn, beside pending interactions, or in a
closed catalog session. Rebinding a buffer to another connection forgets its
pending title requests because request IDs are connection-scoped. The manager
rejects a second rename while any buffer for the same agent has one pending
for that session ID, because replies on different connections can arrive in
any order.

A pending title request keeps its owner until the reply or deadline.
Dismissing a catalog-only buffer with a pending rename defers its removal and
the child's retirement until the request settles. Reopening the catalog
before then reuses that buffer. When an open promotes the catalog-only
connection, the new buffer takes over the catalog's pending title requests.
Closing a buffer with a pending rename is rejected until it settles. Pending
renames do not count as session work, so prompts and turns continue. When a
connection ends, each pending rename is reported as an uncertain failure
before its owner is released, including a dismissed catalog. Mitten does not
retry it.

A response updates the sending buffer and each buffer for the same agent that
is attached to, or opening, the same session. Like saved-session matching,
the session ID must be on the sending connection or in the same directory. An
unknown directory matches only on the sending connection. A buffer that is
opening the session, and a queued open's saved record, also update the title
they will install from the listing.
The manager publishes each outcome in a queue independent of buffers. The TUI
applies outcomes after installing catalog pages and updates rows with the same
session ID and directory. A title confirmed while a list query is outstanding
is also applied to that query's reply, which can carry the older title. The
TUI does not depend on `session_info_update`.
[Catalog query state](../../src/tui_catalog.cpp),
[Close, delete, and rename](../../src/session_manager_lifecycle.cpp),
[Title propagation](../../src/session_manager_routing.cpp).

## Replace or recover a connection

Restart, terminal sign-in, and logout check the work and interactions on
the affected connection. This includes outstanding submissions and reported
background work. Independent children can keep working.

| Operation | Effect |
| --- | --- |
| Restart | Validate the reloaded preset, retire the old child, and reopen the invoking saved session on a new child. Other buffers on the old connection stay readable and disconnected. |
| Restart into a new session | Start a fresh buffer in the invoking directory. From the empty switcher, either restart form starts a new session in the startup directory. |
| Forced restart | After confirmation, replace the connection despite pending work. The confirmation lists the affected buffers. Their unsent drafts and attachments stay local. |
| Terminal sign-in | Reserve the connection for the reviewed terminal command. Successful sign-in replaces the child, restores or creates the invoking session, and leaves the old connection's other buffers disconnected. |
| Manual reopen | Keep the local handle and bind it to a compatible shared connection or a new child. Apply a replay only after a successful open. |
| Unexpected disconnect | Preserve local transcripts and classify outstanding prompts with unknown delivery as uncertain. Retry requires a user action in the original session. |

### Recover from an unresponsive connection

See the [timeout table](specification.md#timeouts-and-resource-limits) for
deadline values and the requests that can expire without disconnecting other sessions. A title that the agent saved after the deadline appears in later
listings.
The executor checks for queued responses before expiring requests.

Cancellation timeout is a recovery hint, not a terminal outcome; a late
completion remains valid. A stopped child is reported separately from a disconnect.
Mitten pauses its control deadlines until the child continues and clears
any active cancellation timer. On continue, it starts a new timer if the
session is still cancelling and Mitten has yet to report a stall.

```mermaid
sequenceDiagram
    participant UI as TUI
    participant M as SessionManager
    participant P as Old child
    participant N as New child

    UI->>M: Cancel foreground work
    M->>P: session/cancel
    alt Agent settles cancellation
        P-->>M: Turn settles
        M-->>UI: Publish the new turn state
    else Cancellation deadline expires
        M-->>UI: Publish the recovery hint
        UI->>UI: Confirm affected buffers
        UI->>M: Confirm forced restart
        M->>M: Retire the old generation
        M->>N: Initialize and open
        N-->>M: Session setup completes
        M-->>UI: Publish the new binding
    end
```

A terminal sign-in reserves the connection while the reviewed interactive
command runs. If that command fails, the reservation is released and the
existing child remains available. On success the manager starts a new
generation and retries the blocked setup or restores the invoking buffer
as appropriate. Other buffers on the replaced child become disconnected.

[Connection-wide operations](../../src/session_manager_lifecycle.cpp),
[Activity and disconnect state](../../src/acp_session.cpp),
[Retry rules](acp-v2.md#retry-uncertain-delivery).

## Invariants and regression coverage

| Invariant | Coverage |
| --- | --- |
| Only the current generation and interaction sequence can answer a question. The same RPC or tool ID can belong to different scopes. | `SessionManager.RoutesConcurrentTurnsAndRequestsOnOneConnection`, `Mitten.MultiSession.CatalogDuringTurnForm` |
| Both ACP versions require the displayed permission choice to be reviewed before confirmation. | `Mitten.MultiSession.PermissionReview.v1`, `Mitten.MultiSession.PermissionReview.v2` |
| A rejected required reply retires the shared generation. Independent connections remain usable, and a reopened buffer rejects the stale choice. | `SessionManager.RetiresOnlyTheSharedGenerationWhenARequiredPermissionReplyCannotBeQueued` |
| Retiring a generation does not wait on the executor for its child to exit. A saved-session load, resume, deletion, or rename for the same agent waits until that child exits, and manager shutdown waits for all retired children. | `SessionManager.ClosesADedicatedConnectionWithoutWaitingForItsChildToExit`, `SessionManager.ReopensASavedSessionOnlyAfterTheRetiredChildExits`, `SessionManager.DeletesClosedHistoryOnlyAfterTheRetiredChildExits`, `Mitten.AgentJobControl.restart` |
| A connection owns one open handshake at a time. The saved identity remains reserved through initialization, authentication, and replay. | `SessionManager.ReservesDedicatedLoadsThroughInitializationAuthenticationAndReplay`, `SessionManager.ClosingAnAuthenticationRequiredOpenReleasesTheSharedHandshake` |
| Early updates become visible as history only after a valid open. An abandoned or rejected load cannot install a late transcript. | `SessionManager.AbandonsOverflowingReplayWithoutAdoptingALateResponse`, `SessionManager.SettlesLaterOpensAfterAManualReopenExceedsTheReplayLimit` |
| On ordinary EOF, the last complete frames reach the session before the disconnect report. Unsubscribing from repaint notifications keeps protocol work and unread events available. | `SessionManager.ProcessesCompletionAndQuestionWhileSubscriberIsPausedAndDrainsBeforeEof` |
| A fatal protocol decoding error stops dispatch of the receive batch and preserves the protocol failure classification. | `SessionManager.StopsRoutingAReceiveBatchAfterAFatalProtocolError` |
| A title response updates only the same session on the sending connection or in the same directory. A title timeout cannot fail a turn on the same connection, and one session has at most one pending rename. | `SessionManager.AppliesAConfirmedTitleToTheMatchingBufferAndKeepsTitleTimeoutsLocal`, `SessionManager.AppliesATitleOnlyToTheSameSessionAcrossDedicatedConnections`, `AcpV1.SetsTitlesDuringATurnAndKeepsThePersistedTitle` |
| A pending rename survives catalog dismissal and promotion, blocks close until it settles, and reports an uncertain failure on disconnect. Opened and queued buffers install the confirmed title. | `SessionManager.KeepsADismissedCatalogUntilItsTitleReplyArrives`, `SessionManager.HandsAPendingCatalogTitleToThePromotedOpen`, `SessionManager.RejectsClosingAPromotedBufferUntilItsRenameSettles`, `SessionManager.ReportsAPendingTitleWhenADismissedCatalogDisconnects`, `SessionManager.AppliesAConfirmedTitleToAQueuedOpen`, `Mitten.MultiSession.RenameSessions` |
| A configuration request can settle before or after the turn it overlaps. Rejection and timeout keep the turn and the last confirmed options. | `AcpV1TurnConfig.*`, `AcpV2.ChangesSettingsDuringATurnWithoutBlockingFollowUps`, `SessionManager.KeepsTheTurnWhenAConfigurationChangeTimesOut` |
| A list timeout cannot fail an unrelated turn. Cancellation timeout preserves the ability to process a late completion. | `SessionManager.RetriesATimedOutListAndIgnoresItsLateResponse`, `SessionManager.ReportsStalledCancellationAndAcceptsLateCompletionInBothVersions` |
| Closing or restarting one connection affects only its buffers. Reopening keeps the saved identity and local draft associated with the invoking handle. | `SessionManager.BlocksDisruptiveActionsOnAWhileBIsBusyAndReopensOnlyAAfterRestart`, [multi-session PTY tests](../../tests/tui_multi_session_test.py) |

The [manager test suite](../../tests/session_manager_test.cpp) checks routing,
deadlines, and publication. The [PTY matrix](../../tests/CMakeLists.txt) uses
mock ACP v1 and v2 agents in shared and dedicated modes.
