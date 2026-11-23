# Concurrent sessions

[Mitten design](design.md) · [Usage](usage.md#work-with-sessions)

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
[Connection selection](../src/session_manager.cpp),
[Preset option](configuration.md#connection-mode).

Relative attachment and file-link paths, editor launches, and Git lookups
use the owning buffer's directory. Creating a session in another directory
passes that directory to the agent and leaves the Mitten process directory
stable. A failed saved-session load keeps its own target ID and directory for
restart.
[Buffer navigation](../src/tui_sessions.cpp),
[Restart and reopen](../src/session_manager_lifecycle.cpp).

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
[Message routing](../src/session_manager.cpp),
[Interaction validation](../src/session_manager_lifecycle.cpp),
[Catalog view](../src/tui_catalog.cpp).

## Open and restore a buffer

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
[Open queue and routing](../src/session_manager.cpp),
[Staging and failure cleanup](../src/acp_v1.cpp),
[Buffer focus](../src/tui_sessions.cpp).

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
dedicated child, if any.

On a live shared connection, local detach records the remote ID so later
messages for it cannot reach another buffer or enter an unrelated replay.
An explicit load can reclaim that ID. A failed load restores detached
routing. Deleting saved history is a separate catalog operation, gated by
the agent capability and rejected while the saved session is open or
reserved.
[Catalog query state](../src/tui_catalog.cpp),
[Close and delete](../src/session_manager_lifecycle.cpp).

## Replace or recover a connection

Restart, terminal sign-in, and logout check the work and interactions on
the affected connection. This includes outstanding submissions and reported
background work. Independent children can keep working.

| Operation | Effect |
| --- | --- |
| Restart | Validate the reloaded preset, retire the old child, and reopen the invoking saved session on a new child. Other buffers on the old connection stay readable and disconnected. |
| Restart into a new session | Start a fresh buffer in the invoking directory. From the empty welcome screen, either restart form starts a new session in the startup directory. |
| Terminal sign-in | Reserve the connection for the reviewed terminal command. Successful sign-in replaces the child, restores or creates the invoking session, and leaves the old connection's other buffers disconnected. |
| Manual reopen | Keep the local handle and bind it to a compatible shared connection or a new child. Apply a replay only after a successful open. |
| Unexpected disconnect | Preserve local transcripts and classify outstanding prompts with unknown delivery as uncertain. Retry requires a user action in the original session. |

[Connection-wide operations](../src/session_manager_lifecycle.cpp),
[Activity and disconnect state](../src/acp_v1.cpp),
[Retry rules](acp-v2.md#retry-uncertain-delivery).

The [PTY matrix](../tests/CMakeLists.txt) covers ACP v1 and v2 with shared
and dedicated children. It uses mock agents and explicit synchronization
to test two working directories, overlapping submissions, and retained
buffer state. See the [review history](multi-session-implementation-issues.md)
for the individual regression cases and the historical real-agent smoke run.
