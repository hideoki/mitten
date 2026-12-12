# ACP v2 preview

[Technical specification](specification.md#acp-support) · [Session lifecycle](session-lifecycle.md) ·
[Choose an ACP version](../user/usage.md#choose-an-acp-version)

Mitten uses ACP v1 by default and can opt in to the draft ACP v2 protocol.
Both versions use the same stdio transport, session manager, and terminal
interface. Each connection selects its protocol before opening a session.

This reference describes v2 negotiation and wire behavior. See
[session lifecycle](session-lifecycle.md) for routing, operation eligibility,
and interaction requirements shared across versions.
[ACP v2 migration guide](https://agentclientprotocol.com/protocol/v2/migration).

## Schema compatibility

The initial implementation used `schema-v2.0.0-beta.3` as its wire
reference. Each later review compares the stable `schema.json` and the
`schema.unstable.json` of a release with the previous reviewed release.
A schema review checks only the shapes that Mitten sends and decodes.
It does not test interoperability with an agent. See the
[agent compatibility matrix](../user/agent-compatibility.md) for observed
adapter behavior.

The `schema-v2.0.0-beta.6` review against beta.5 found one wire change that
affects Mitten: `usage_update` patch semantics. Other definitions that
Mitten sends and decodes are unchanged apart from descriptions.

| Beta.6 change | Effect on Mitten |
| --- | --- |
| `usage_update` no longer requires `used` and `size`. Each of `used`, `size`, and `cost` is an independent patch ([ACP PR #3091](https://github.com/agentclientprotocol/agent-client-protocol/pull/3091)). | Mitten applies the patches as described in [usage updates](#usage-updates). |
| The stable schema adds the `session.title` capability and `session/set_title`. These were unstable in beta.5. | The wire format is unchanged. Client-set titles ([#103](https://github.com/hideoki/mitten/issues/103)) need no change. |
| The unstable schema adds error code `-32004` (overloaded). | The error is reported like other agent errors. |

The `session/new`, `session/resume`, and unstable `session/options` requests
keep `additionalDirectories` and `mcpServers` as optional arrays. Mitten omits
`additionalDirectories` when the agent does not advertise workspace roots and
otherwise sends an array, never `null`
([#101](https://github.com/hideoki/mitten/issues/101)). It does not send
`mcpServers` on v2. MCP-over-ACP and session fork remain unimplemented.

The `schema-v2.0.0-beta.5` review against beta.4 found only additions and
description changes. No implemented feature needs a wire change. Definitions
for permission requests, options, and outcomes, session setup, configuration
values, session updates, and prompts are unchanged.

| Beta.5 change | Effect on Mitten |
| --- | --- |
| The stable schema adds the `auth.status` agent capability, the `auth/status` request, and the `auth/status_update` notification. These were unstable in beta.4. | Mitten ignores the capability and does not send `auth/status`. The session manager does not route the notification, so the notification has no effect. V2 sign-in stays outside Mitten. |
| The stable schema adds the `speed` configuration option category. | Categories are optional strings. The settings line already shows a speed option, and boolean values are sent with `"type":"boolean"`. |
| The unstable schema adds the `quota` agent capability, the `quota/status` request, the `quota/status_update` notification, and error code `-32003` with `QuotaExceededErrorData`. | Mitten reads quota on request and applies the notification when the agent advertises the capability. See [ACP support](specification.md#acp-support). A `-32003` error is reported like other agent errors, and its data is ignored. |

The v1 schemas in the same release add the same authentication status,
speed category, and unstable quota definitions. Mitten supports the quota
definitions with both versions and ignores authentication status.
[Beta.6 release notes](https://github.com/agentclientprotocol/agent-client-protocol/releases/tag/schema-v2.0.0-beta.6) ·
[Beta.6 schema](https://github.com/agentclientprotocol/agent-client-protocol/blob/schema-v2.0.0-beta.6/schema/v2/schema.json) ·
[Beta.6 unstable schema](https://github.com/agentclientprotocol/agent-client-protocol/blob/schema-v2.0.0-beta.6/schema/v2/schema.unstable.json) ·
[Release notes](https://github.com/agentclientprotocol/agent-client-protocol/releases/tag/schema-v2.0.0-beta.5) ·
[Beta.5 schema](https://github.com/agentclientprotocol/agent-client-protocol/blob/schema-v2.0.0-beta.5/schema/v2/schema.json) ·
[Beta.5 unstable schema](https://github.com/agentclientprotocol/agent-client-protocol/blob/schema-v2.0.0-beta.5/schema/v2/schema.unstable.json) ·
[Compatibility tests](../../tests/acp_v2_test.cpp) ·
[Notification routing](../../src/session_manager_routing.cpp)

## Negotiate a connection

The v2 `initialize` sends `info` and `capabilities`. A v2 result needs
implementation info and the session capability. The session capability
enables list, resume, and close. Mitten checks deletion, image input, and
`session.additionalDirectories` and `session.systemPrompt` separately.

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
[Transport replacement](../../src/session_manager_executor.cpp).

## Restore history and live state

Mitten resumes with `replayFrom: {"type":"start"}`. A successful response
must follow a single `replay_complete` marker and a valid `state_update` for
the target session. Empty history is valid. Other sessions on the same
connection keep receiving their updates during replay.

When the agent advertises `session.additionalDirectories`, `session/new` and
`session/resume` carry the full effective list of absolute paths, including
an empty list. `cwd` remains the primary directory. See the
[current v2 session setup schema](https://agentclientprotocol.com/protocol/v2/session-setup#additional-workspace-roots).

When the agent advertises `session.systemPrompt`, `session/new` and
`session/resume` can also carry `systemPrompt` with mode `append` and one
text content block. Mitten rejects an open that requests a system prompt
without this capability. Omitting the field on resume lets the agent decide
whether to keep a previously stored prompt.
[ACP v2 system prompt](https://agentclientprotocol.com/protocol/v2/session-setup#system-prompt).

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
[Uncertain submissions](../../src/acp_session.cpp), [Retry checks](../../src/acp_v2.cpp).

## Transcript and background activity

| Event | Mitten representation |
| --- | --- |
| User message, agent message, or thought | Session-local entry identified by role and message ID. A full message replaces its content, and a chunk appends to it. |
| Tool call | Activity keyed by tool call ID, with patchable metadata, structured content, and streamed chunks. |
| Terminal | Activity keyed by terminal ID. A snapshot replaces output and chunks append. Mitten filters terminal escape sequences and retains up to 256 KiB of output per terminal. |
| Subagent | Activity keyed by child session ID. The parent can receive state updates for a known child on the same connection. |
| Background snapshot | Activity references by kind and ID. An absent or null list means unknown. An empty list means no reported background work. |

Tool and terminal patch fields keep their prior value when omitted and
clear on explicit `null` where supported. A malformed field is treated as
omitted. Background work can remain visible while the foreground is idle.

V2 patch fields share one representation, `Patch<T>`: empty keeps the
destination, an engaged empty value clears it, and an engaged value
replaces it. `wire::read_patch` decodes a raw field as omitted, `null`,
a valid value, or malformed, and each consumer applies its schema's rule
for malformed values: activity updates treat them as omitted, permission
subjects reject the request, and usage updates follow
[usage updates](#usage-updates). Field-specific transforms and validation
stay with each consumer.
[Patch representation](../../src/acp_patch.hpp),
[Wire decoding](../../src/acp_patch_wire.hpp).

Each session owns an `ActivityTracker` keyed by activity kind and ID. It
merges normalized patches and tracks cancellation candidates and pending
replies. Terminal output is emitted to the transcript as events. The
session decodes wire updates, controls replay and reset, and sends
cancellation requests. A successful open clears tracking state before
applying committed replay. A disconnect releases pending cancellations
while retaining the activity records.

Each terminal activity has its own `TerminalTextFilter`, which carries
escape parser state across chunks. A decoded replacement snapshot resets
the filter before processing the replacement bytes. Empty data and
`null` also reset the filter and clear the output. Omitted or malformed
output fields leave the filter state intact.
[Terminal text filter](../../src/terminal_text_filter.hpp) ·
[Filter tests](../../tests/terminal_text_filter_test.cpp).

Stopping a particular activity requires its advertised cancel capability.
Mitten tracks `tool_call/cancel` and `terminal/cancel` as requests until
their replies arrive. Subagents receive a `session/cancel` notification
addressed to the child session ID. Subsequent updates report the activity's
result.
[Activity handlers](../../src/acp_v2_tools.cpp),
[Activity tracker](../../src/activity_tracker.hpp),
[Transcript model and output limit](../../src/transcript_content.cpp).

## Review permission requests

`session/request_permission` is available on a negotiated v2 connection
without a separate permission capability. The permission request, subject,
options, and outcomes use the same wire shape in schema beta.3 through beta.6
and in the [ACP v2 preview specification](https://agentclientprotocol.com/protocol/v2/tool-calls#requesting-permission).
The v2 decoder maps the request into the approval view shared with v1.
The view shows the request title and optional description separately from
its subject. A `tool_call` subject patches the stored tool call and shows
the resulting details. Mitten validates recognized fields before applying
the patch or staging it for resume. An omitted field keeps its cached
value, and an allowed `null` clears or resets it. Unknown fields are
accepted. Malformed recognized fields return JSON-RPC error `-32602`
before the request is shown or the tool state is changed.
A `command` subject shows the command, absolute working directory, and
any supplied activity IDs. The adapter runs an approved operation.
The permission summary presents recognized input fields and any additional
input fields with their values. The expanded review shows the full raw input
and the raw subject when available.

The view starts with no option selected. It shows the offered names and
kinds, including custom kinds. The active request must be visible at the
current terminal size before navigation or dismissal. The same rendered
choice checks apply to both protocol versions, including review across pages
for a tall option. [Permission confirmation](session-lifecycle.md#permission-confirmation)

Choosing any option returns `selected` with that option's ID, including
for rejection. Dismissal and an unknown subject type return `cancelled`.
Mitten returns an error for malformed envelopes, invalid required fields,
duplicate option IDs, and requests without an attached buffer or known
resume target. Mitten displays child sessions as subagent activities.

Each buffer queues its own permission requests. A request can arrive while
foreground work is idle. During resume, the client stages the tool subject
in wire order and exposes the request after a valid resume. A failed
resume cancels pending requests for that open. `session/cancel` asks the
agent to stop foreground work. Mitten withdraws the matching permission
when the agent sends `$/cancel_request`, leaving other foreground and
background requests pending. A disconnect clears the old requests, and
the agent can reestablish them on resume.
[Reply delivery failures](session-lifecycle.md#reply-delivery-failures)

[Pinned beta.3 schema](https://github.com/agentclientprotocol/agent-client-protocol/blob/schema-v2.0.0-beta.3/schema/v2/schema.json) ·
[Beta.4 schema](https://github.com/agentclientprotocol/agent-client-protocol/blob/schema-v2.0.0-beta.4/schema/v2/schema.json) ·
[Beta.5 schema](https://github.com/agentclientprotocol/agent-client-protocol/blob/schema-v2.0.0-beta.5/schema/v2/schema.json) ·
[ACP v2 cancellation](https://agentclientprotocol.com/protocol/v2/cancellation) ·
[Permission decoder](../../src/acp_v2_tools.cpp)

## Shared features and v1-only operations

Mitten shares its plan, usage, session metadata, client-set title, notice,
compaction, and configuration handling across ACP versions. V2 advertises
title support at `capabilities.session.title`. V2 uses `configId` and typed
choice or boolean values for configuration requests, and advertises
slash commands as typed entries. It supports session-scoped and
request-scoped form and URL elicitations.

Use ACP v1 for Mitten-managed sign-in and sign-out and preset MCP servers.
V2 session setup reports when direct agent sign-in is required and rejects
presets with MCP servers.
[Session setup](../../src/acp_session.cpp), [Configuration requests](../../src/acp_session_config.cpp),
[Elicitation dispatch](../../src/acp_turn.cpp).

### Usage updates

V2 treats `used`, `size`, and `cost` in `usage_update` as independent
patches. An omitted field keeps the last value, `null` clears it, and a
valid value replaces it. Mitten keeps a reported context value when the
other value is unknown. A malformed `used` or `size` rejects the whole
update. A malformed `cost` keeps the stored cost, as the schema's
default-on-error rule requires, and does not block the context patches.
Values belong to the session that reported them and are cleared when
another session opens in the buffer. The prompt header, information view,
and session switcher show a context percentage only when both values are
known and `size` is nonzero. The information view shows a known count on
its own. V1 still requires both `used` and `size`, keeps the stored context
when `size` is zero while still applying a valid cost, and ignores a `null`
or malformed cost.
[Usage handler](../../src/acp_updates.cpp)

## Verification

The [ACP v2 fixtures](../../tests/acp_v2_test.cpp) cover fallback, staged replay,
out-of-order submission and activity, cancellation, retries, and tool and
terminal updates. The [multi-session PTY matrix](../../tests/CMakeLists.txt)
exercises v2 in both connection modes. A separate PTY test on a shared
connection uses a mock agent to check permission choices and withdrawal
across buffers, including input when a request or highlight is out of view.
See the [agent compatibility matrix](../user/agent-compatibility.md) for checks
with specific adapter versions.
