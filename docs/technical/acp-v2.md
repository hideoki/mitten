# ACP v2 preview

[Technical specification](specification.md#acp-support) · [Session lifecycle](session-lifecycle.md) ·
[Choose an ACP version](../user/usage.md#choose-an-acp-version)

Mitten uses ACP v1 by default and can opt in to the draft ACP v2 protocol.
Both versions use the same stdio transport, session manager, and terminal
interface. Each connection selects its protocol before opening a session.

The initial v2 implementation used `schema-v2.0.0-beta.3` as its wire
reference. The sections below describe Mitten's implementation.
[Draft schema release](https://github.com/agentclientprotocol/agent-client-protocol/releases/tag/schema-v2.0.0-beta.3),
[ACP v2 migration guide](https://agentclientprotocol.com/protocol/v2/migration).

## Negotiate a connection

The v2 `initialize` sends `info` and `capabilities`. A v2 result needs
implementation info and the session capability. The session capability
enables list, resume, and close. Mitten checks deletion, image input, and
`session.additionalDirectories` separately.

| Initialize result | Mitten action |
| --- | --- |
| Selects v2 with valid info and session capability | Keep the child and open using the v2 session messages. |
| Selects v1 | Replace the child, allocate a fresh connection generation, and send the full v1 initialization. |
| Returns an RPC error, an unsupported version, or an invalid result | Fail the initialization and report the diagnostic. |

The fallback runs once. The replacement uses v1 initialization fields,
including terminal sign-in capability when the agent command permits it.
The v2 envelope decoder distinguishes a notification's absent ID from
an explicit `null`. A null-ID error is a connection diagnostic. A malformed
response for a known pending ID fails the connection, and the owning
session can preserve uncertain prompt delivery.
[Negotiation and envelope decoding](../../src/agent_connection.cpp),
[Transport replacement](../../src/session_manager.cpp).

## Restore history and live state

Mitten resumes with `replayFrom: {"type":"start"}`. A successful response
must follow a single `replay_complete` marker and a valid `state_update` for
the target session. Empty history is valid. Other sessions on the same
connection keep receiving their updates during replay.

When the agent advertises `session.additionalDirectories`, `session/new` and
`session/resume` carry the full effective list of absolute paths, including
an empty list. `cwd` remains the primary directory. See the
[current v2 session setup schema](https://agentclientprotocol.com/protocol/v2/session-setup#additional-workspace-roots).

```mermaid
sequenceDiagram
    participant S as Opening session
    participant A as ACP v2 agent

    S->>A: session/resume with replayFrom set to start
    loop Historical events for the target session
        A-->>S: session/update
        S->>S: Stage the event
    end
    A-->>S: replay_complete
    A-->>S: state_update with current foreground and background
    A-->>S: session/resume result
    S->>S: Validate marker, state, and result
    S->>S: Apply replay and current state together
```

Historical state updates leave the current foreground and background
unchanged. After the marker, Mitten applies the current snapshot. A
resumed conversation can already be running or waiting for action.
If the open fails or replay is incomplete, the staged events are
discarded and the existing transcript stays readable.
[Replay validation and application](../../src/acp_v2.cpp),
[Open transaction and limits](session-lifecycle.md#open-and-restore-a-buffer).

## Deliver a prompt and follow foreground work

Mitten assigns each submission an `idempotencyKey` and tracks it under its
outbound RPC ID. A successful `session/prompt` response settles insertion
and contains the inserted `messageId`. The agent's `user_message` supplies
the visible prompt. Foreground `state_update` events drive running,
requires-action, and idle status independently.

```mermaid
sequenceDiagram
    participant M as Mitten
    participant A as ACP v2 agent

    M->>A: session/prompt with RPC ID and idempotencyKey
    par Insertion acknowledgement
        A-->>M: Prompt result with messageId
        M->>M: Settle the pending submission by RPC ID
    and Session events
        A-->>M: user_message for the inserted prompt
        A-->>M: state_update running
        A-->>M: Agent message and activity updates
        A-->>M: state_update idle with stop reason
    end
```

The two streams can interleave. The diagram shows one possible event order.
An idle submission acknowledged before its first activity can remain in a
waiting state. Foreground work can finish while a follow-up still awaits
insertion. The agent decides when to insert each follow-up. A pre-insertion
rejection reports the error and original prompt. An idle update can carry
a stop reason and error details. An unrecognized foreground state is treated
as busy.

`session/cancel` is a notification. Mitten marks the submissions pending
at send time as cancellation targets and continues to correlate their
individual responses. Later submissions get independent tracking.
The agent reports the end of foreground work in a state update.
[Prompt, foreground, and cancellation handling](../../src/acp_v2.cpp).

### Retry uncertain delivery

A disconnect or a malformed success response can leave a submission's
delivery uncertain. Mitten keeps its original content and key in memory.
An explicit retry checks the original protocol, reported agent name,
remote session ID, working directory, and image capability. It resends
the original content and v2 key. An agent that has forgotten the key can
execute the prompt again. An accepted retry can refer to an earlier
insertion and require no new foreground work.
[Uncertain submissions](../../src/acp_v1.cpp), [Retry checks](../../src/acp_v2.cpp).

## Transcript and background activity

| Event | Mitten representation |
| --- | --- |
| User message, agent message, or thought | Session-local entry identified by role and message ID. A full message replaces its content, and a chunk appends to it. |
| Tool call | Activity keyed by tool call ID, with patchable metadata, structured content, and streamed chunks. |
| Terminal | Activity keyed by terminal ID. A snapshot replaces output and chunks append. Mitten filters terminal escape sequences and retains up to 256 KiB of output per terminal. |
| Subagent | Activity keyed by child session ID. The parent can receive state updates for a known child on the same connection. |
| Background snapshot | Activity references by kind and ID. An absent or null list means unknown. An empty list means no reported background work. |

Tool and terminal patch fields keep their prior value when omitted and
clear on explicit `null` where supported. Background work can remain
visible while the foreground is idle.

Stopping a particular activity requires its advertised cancel capability.
Mitten tracks `tool_call/cancel` and `terminal/cancel` as requests until
their replies arrive. Subagents receive a `session/cancel` notification
addressed to the child session ID. Subsequent updates report the activity's
result.
[Activity handlers](../../src/acp_v2_tools.cpp),
[Transcript model and output limit](../../src/transcript_content.cpp).

## Shared features and v1-only operations

Mitten shares its plan, usage, session metadata, notice, compaction, and
configuration handling across ACP versions. V2 uses `configId` and typed
choice or boolean values for configuration requests, and advertises
slash commands as typed entries. It supports session-scoped and
request-scoped form and URL elicitations.

Use ACP v1 for tool permission requests, Mitten-managed sign-in and
sign-out, preset MCP servers, and system prompts. V2 session setup reports when direct agent sign-in is required
and rejects presets that request the v1-only session options.
[Session setup](../../src/acp_v1.cpp), [Configuration requests](../../src/acp_v1_turn.cpp),
[Elicitation dispatch](../../src/acp_v1_turn.cpp).

## Verification

The [ACP v2 fixtures](../../tests/acp_v2_test.cpp) cover fallback, staged replay,
out-of-order submission and activity, cancellation, retries, and tool and
terminal updates. The [multi-session PTY matrix](../../tests/CMakeLists.txt)
exercises v2 in both connection modes with mock agents. See the
[agent compatibility matrix](../user/agent-compatibility.md) for checks
with specific adapter versions.
