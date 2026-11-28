# Session lifecycle and routing

[Architecture](architecture.md) ·
[Session behavior](specification.md#sessions-and-recovery) ·
[Work with sessions](../user/usage.md#work-with-sessions)

## Buffers and connections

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
| `Ready` | An attached session can accept prompts and idle commands. A prompt enters `Running`. Close, delete, settings, and sign-out each have their own state. |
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

## Open and restore a buffer

Additional workspace roots belong to the individual session. The manager
retains them when it replaces a buffer's connection and passes the full
list on reopen. A new session can use the agent preset's defaults or an
explicit list, including an empty one. For an unknown saved session, a
compatible connection checks up to three `session/list` pages for metadata.
If the roots are still unknown on startup with `--resume`, the opening
buffer waits for a local form response before sending `session/load` or
`session/resume`. The TUI switcher and catalog use an empty list when an
ordinary Enter selection has no reported roots.

For a session open, the manager carries the preset prompt, omission, or
explicitly selected snippet to the session along with the roots. After ACP
negotiation and before the open request, the session expands the snippet
against the target directory, agent and preset names, and settings already
known for that session. Automatic preset expansion requires no user fields.
Expansion errors fail the open before it sends `session/new`, `session/load`,
or `session/resume`. A successful open records the effective prompt for
connection restart and terminal sign-in. An explicit reopen resolves the
preset again unless the operation supplies an override. Mitten keeps roots
and the effective prompt in memory for the lifetime of the relevant buffer.
[ACP v1 system prompt](https://agentclientprotocol.com/protocol/v1/session-setup#system-prompt) ·
[ACP v2 system prompt](https://agentclientprotocol.com/protocol/v2/session-setup#system-prompt).

Startup, new conversations, and saved-session opens use the same manager
reservation and setup mechanism. A saved session is reserved before child
initialization and remains reserved through authentication and replay.
A duplicate catalog open can select the existing handle. Restart and manual
reopen check for a competing reservation before they change connections.
Saved identity checks use the agent identity, remote ID, and directory where
needed. Agent identity is the preset name or the original explicit argument
vector.

Each connection has one active open handshake. Sessions already attached
keep receiving their messages while a new open waits. The opening session
stages early updates, with limits of 65,536 updates and 64 MiB of session IDs
and payloads. A load accepts staged updates only for the requested ID.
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
Dismissing it cancels its query and reaps a temporary child. A pending list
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

Initialization and other control requests have a 30-second deadline.
Session creation, load, resume, and agent authentication have a two-minute
deadline. An expired `session/list` fails that query and keeps the
connection. Other control timeouts disconnect the affected connection
because the remote state is uncertain. The executor checks for queued
responses before expiring requests.

A normal prompt has no deadline. If cancellation has not settled after
10 seconds, Mitten shows a recovery hint and continues accepting a late
completion. A stopped child is reported separately from a disconnect.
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
