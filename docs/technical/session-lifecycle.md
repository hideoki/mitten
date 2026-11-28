# Session lifecycle and routing

[Architecture](architecture.md) ·
[Session behavior](specification.md#sessions-and-recovery) ·
[Work with sessions](../user/usage.md#work-with-sessions)

## Buffers and connections

This reference owns session identities, lifecycle transitions, routing,
open transactions, and recovery. The protocol-specific details for v2
are in [ACP v2 preview](acp-v2.md).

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
[Connection selection](../../src/session_manager.cpp),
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
| `Starting` | A buffer is reserved or a child is initializing. Successful negotiation starts a new or saved open, or makes a catalog-only context `Closed`. An ACP v2 fallback starts a fresh child with ACP v1. Initialization failure leads to `Failed`. |
| `ReviewingRoots` | The opening buffer is looking up or waiting for confirmation of a saved session's workspace roots. |
| `CreatingSession` | Starts with `session/new`. A valid reply establishes the remote ID and enters `Ready`. Creation failure follows the open failure rules below. |
| `LoadingSession` | Starts with `session/load` or `session/resume`. The buffer adopts the session only after a valid reply and the replay required by the negotiated protocol. Load failure follows the open failure rules below. |
| `Ready` | An attached session is in the lifecycle state for accepting a new turn, subject to operation guards. This alone does not establish whether an operation is allowed. A prompt can enter `Running`. Close, delete, settings, and sign-out each have their own state. |
| `Running` | A v1 prompt is outstanding, or v2 work or a submission is outstanding. Follow-up prompts are possible on v2. A turn finishes under the rules below. A cancel request can enter `Cancelling`. |
| `Cancelling` | Mitten sends `session/cancel` to request an end to foreground work. The session settles when the v1 reply arrives or v2 foreground state and pending submissions settle. The cancellation timer can flag an unresponsive agent while the session is still cancelling. |
| `AuthenticationRequired` | A supported v1 operation reports that sign-in is required. An affected open retains its target and reservation. Agent sign-in enters `Authenticating`. A successful terminal sign-in starts a replacement child. |
| `Authenticating` | A v1 `authenticate` request is in flight. Success retries an open blocked by sign-in or restores idle state. Failure returns to `AuthenticationRequired` when sign-in was required, or restores the previous idle state for optional sign-in. |
| `LoggingOut` | A capability-gated `logout` request reserves the connection. Its response releases that reservation and restores idle state. |
| `SettingConfig` | A configuration write is in flight. Its response restores idle state. On success Mitten applies the returned options. Initial preset settings can repeat this step before accepting a prompt. |
| `ClosingSession` | A capable agent is closing an idle session. Success or an already-absent session clears the binding and lets the manager remove the buffer. A rejected close keeps the buffer. |
| `DeletingSession` | The catalog asked a capable agent to delete saved history. The result returns to the prior idle state and updates the catalog on success or an already-absent session. Deleting the context's own remote session clears its binding. |
| `Closed` | There is no attached remote session in this context. A catalog-only child uses this state after initialization and can still list sessions when supported. |
| `Failed` | Setup cannot settle successfully, or the transport or protocol connection failed. Depending on the retained target and available capabilities, the user can reopen the saved session, restart the child, or start a new session. |

### Operation eligibility

Do not use `State::Ready` as a general idle or permission check. A ready
session can still have pending interactions or reported background work.
These predicates and connection-level guards have different purposes.

| Concept | Meaning |
| --- | --- |
| `Session::State` | Local lifecycle state; not the complete operational state. |
| V2 foreground state and pending insertions | Agent-reported work and client-tracked submissions determine turn progress. See [v2 prompt delivery](acp-v2.md#deliver-a-prompt-and-follow-foreground-work). |
| `Session::can_submit()` | Requires no pending initial settings and either Ready or (in v2) Running/Cancelling. It does not by itself check every UI or connection constraint. |
| `Session::can_cancel()` | Allows cancellation of a running turn and, in v2, further cancellation when new work or uncancelled submissions remain while cancelling. |
| `Session::has_pending_work()` | Checks pending permissions, elicitations, submissions, initial settings, reported background work, activity cancellations, and lifecycle state. It is not a complete connection-wide predicate. |
| Stopped child | Tracked separately from the session state; snapshots suppress operations such as submit and cancel while stopped. |
| Connection transition and open reservation | Manager-level guards protect terminal sign-in, logout, and open operations. Disruptive operations check affected buffers, not just the invoking session. |

Use the named manager operations and their guards rather than reproducing
these checks in the TUI. The rendered snapshot is a view of state, not
authorization to bypass checks on the executor.

[Session predicates](../../src/acp_v1.cpp) ·
[Turn predicates](../../src/acp_v1_turn.cpp) ·
[Snapshot](../../src/session_manager.cpp) ·
[Manager guards](../../src/session_manager.hpp) ·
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

An unrecognized notification or a reply with no pending ID cannot advance a
session state. Invalid request envelopes or unowned requests can receive
protocol errors. A malformed matching ACP v2 response can fail the
connection. Session updates for a detached ID are discarded. The recovery
path applies to transport failures and control requests whose remote
outcome became uncertain.

[State enumeration](../../src/acp_v1.hpp),
[ACP v1 transitions](../../src/acp_v1.cpp),
[ACP v2 replay and turn state](../../src/acp_v2.cpp),
[Generation and message validation](../../src/agent_connection.cpp).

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
[Message routing](../../src/session_manager.cpp),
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
[Prompt and interaction state](../../src/acp_v1_turn.cpp),
[URL review](../../src/tui_form.cpp), [Catalog interactions](../../src/tui_catalog.cpp).

## Interaction safety

These are requirements for changes to agent-initiated permissions and
questions. They apply across protocol versions; known implementation gaps
are tracked separately.

- Preserve inbound request identity and scope through routing, display,
  selection, response, withdrawal, and disconnect. Validate the local
  handle, connection generation, and interaction sequence on the executor.
- Require an explicit choice for approval. Never apply an input intended
  for a withdrawn or replaced interaction to a new request.
- A confirmation must correspond to the request and choice presented to
  the user; preserve enough context for an informed decision. Reject or
  cancel malformed approval subjects rather than approving stale data.
- Keep the original interaction pending until its response is accepted
  by the transport or the connection is consistently failed. Never
  silently reuse or retry an old approval on another generation.

Currently v2 has a rendered-request and highlighted-choice guard; v1 does
not enforce the same guard. The requirements above describe the intended
invariants, not guarantees for all current code paths. See the known gaps
in [#45](https://github.com/hideoki/mitten/issues/45) (subject validation),
[#46](https://github.com/hideoki/mitten/issues/46) (send failure),
[#47](https://github.com/hideoki/mitten/issues/47) (v1 input guard),
[#48](https://github.com/hideoki/mitten/issues/48) (long options), and
[#49](https://github.com/hideoki/mitten/issues/49) (display escaping).

For exact v2 permission wire behavior see
[ACP v2 permissions](acp-v2.md#review-permission-requests).
[TUI input](../../src/tui_input.cpp) · [TUI permission rendering](../../src/tui_render.cpp) ·
[Interaction response routing](../../src/session_manager_lifecycle.cpp)

## Open and restore a buffer

Additional workspace roots belong to the individual session. The manager
retains them when it replaces a buffer's connection and passes the full
list on reopen. A new session can use the agent preset's defaults or an
explicit list, including an empty one. For an unknown saved session, a
compatible connection checks up to three `session/list` pages for metadata.
If the roots are still unknown, the opening buffer waits for a local form
response before sending `session/load` or `session/resume`. No roots are
stored by Mitten outside the running process.

Startup, new conversations, and saved-session opens use the same manager
reservation and setup mechanism. A saved session is reserved before child
initialization and remains reserved through authentication and replay.
A duplicate catalog open can select the existing handle. Restart and manual
reopen check for a competing reservation before they change connections.
Saved identity checks use the agent identity, remote ID, and directory where
needed.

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
[Open queue and routing](../../src/session_manager.cpp),
[Staging and failure cleanup](../../src/acp_v1.cpp),
[Buffer focus](../../src/tui_sessions.cpp).

## Browse or close sessions

The saved catalog prefers the invoking connection. It can reuse another
live connection for the same agent or start a temporary catalog-only child.
The picker tracks the current query, directory filter, and opaque cursor.
Dismissing it abandons its pending query locally, forgets the outbound RPC,
and cancels associated elicitations. A late list response is ignored; this
is not a remote cancellation of the list operation. A temporary catalog-only
child is reaped. A pending list operation has its own state, so a conversation
can continue independently.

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
[Catalog query state](../../src/tui_catalog.cpp),
[Close and delete](../../src/session_manager_lifecycle.cpp).

## Replace or recover a connection

Restart, terminal sign-in, and logout check the work and interactions on
the affected connection. This includes outstanding submissions and reported
background work. Independent children can keep working.

| Operation | Effect |
| --- | --- |
| Restart | Validate the reloaded preset, retire the old child, and reopen the invoking saved session on a new child. Other buffers on the old connection stay readable and disconnected. |
| Restart into a new session | Start a fresh buffer in the invoking directory. From the empty welcome screen, either restart form starts a new session in the startup directory. |
| Forced restart | After confirmation, replace the connection despite pending work. The confirmation lists the affected buffers. Their unsent drafts and attachments stay local. |
| Terminal sign-in | Reserve the connection for the reviewed terminal command. Successful sign-in replaces the child, restores or creates the invoking session, and leaves the old connection's other buffers disconnected. |
| Manual reopen | Keep the local handle and bind it to a compatible shared connection or a new child. Apply a replay only after a successful open. |
| Unexpected disconnect | Preserve local transcripts and classify outstanding prompts with unknown delivery as uncertain. Retry requires a user action in the original session. |

### Recover from an unresponsive connection

See the [timeout table](specification.md#timeouts-and-resource-limits) for
deadline values. Catalog list expiry is query-local; other control timeouts
disconnect the affected connection because the remote state is uncertain.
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
[Activity and disconnect state](../../src/acp_v1.cpp),
[Retry rules](acp-v2.md#retry-uncertain-delivery).

## Invariants and regression coverage

| Invariant | Coverage |
| --- | --- |
| Only the current generation and interaction sequence can answer a question. The same RPC or tool ID can belong to different scopes. | `SessionManager.RoutesConcurrentTurnsAndRequestsOnOneConnection`, `Mitten.MultiSession.CatalogDuringTurnForm` |
| A connection owns one open handshake at a time. The saved identity remains reserved through initialization, authentication, and replay. | `SessionManager.ReservesDedicatedLoadsThroughInitializationAuthenticationAndReplay`, `SessionManager.ClosingAnAuthenticationRequiredOpenReleasesTheSharedHandshake` |
| Early updates become visible as history only after a valid open. An abandoned or rejected load cannot install a late transcript. | `SessionManager.AbandonsOverflowingReplayWithoutAdoptingALateResponse`, `SessionManager.SettlesLaterOpensAfterAManualReopenExceedsTheReplayLimit` |
| The last complete frames reach the session before a disconnect failure. Unsubscribing from repaint notifications keeps protocol work and unread events available. | `SessionManager.ProcessesCompletionAndQuestionWhileSubscriberIsPausedAndDrainsBeforeEof` |
| A list timeout cannot fail an unrelated turn. Cancellation timeout preserves the ability to process a late completion. | `SessionManager.RetriesATimedOutListAndIgnoresItsLateResponse`, `SessionManager.ReportsStalledCancellationAndAcceptsLateCompletionInBothVersions` |
| Closing or restarting one connection affects only its buffers. Reopening keeps the saved identity and local draft associated with the invoking handle. | `SessionManager.BlocksDisruptiveActionsOnAWhileBIsBusyAndReopensOnlyAAfterRestart`, [multi-session PTY tests](../../tests/tui_multi_session_test.py) |

The [manager test suite](../../tests/session_manager_test.cpp) checks routing,
deadlines, and publication. The [PTY matrix](../../tests/CMakeLists.txt) uses
mock ACP v1 and v2 agents in shared and dedicated modes.
