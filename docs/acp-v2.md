# ACP v2 implementation proposal

## Baseline

ACP v2 is in Preview. Use the `schema.json` asset from `schema-v2.0.0-beta.3`
(published 2026-11-21) as the reference for wire fixtures. Keep ACP v1 as
the default and offer v2 through an explicit client opt-in when the first
usable workflow is ready. Negotiate optional features separately from the
protocol version. [Schema release](https://github.com/agentclientprotocol/agent-client-protocol/releases/tag/schema-v2.0.0-beta.3),
[migration guide](https://agentclientprotocol.com/protocol/v2/migration).

## Connection and session boundaries

Keep the subprocess and newline framing in `StdioTransport`. Select the wire
handler for each connection from the `initialize` response before opening a
session. `acp_v1::Client` currently sends v1 initialization itself and is owned
directly by the TUI. Add v2 DTOs and handlers alongside it, and share the
application-facing types as the v2 handlers need them. Keep v2 envelope rules
at the protocol boundary. The current `rpc::Incoming` represents request IDs
with `optional<Id>`, so v2 parsing must distinguish an absent ID from `null`
and support errors with `id: null` and structured `error.data`.
[Current client](../src/acp_v1.cpp), [TUI wiring](../src/tui.cpp),
[JSON-RPC types](../src/json_rpc.hpp), [v2 overview](https://agentclientprotocol.com/protocol/v2/overview).

The v2 `initialize` request and response use `info` and `capabilities`. If a
v1-only peer answers a v2 request with v1, start a fresh connection and send
the full v1 initialization so the peer receives the v1 capability fields,
including terminal sign-in support. Bound this fallback to one attempt.
Report other initialization failures with the agent's diagnostic.
[Version negotiation](https://agentclientprotocol.com/protocol/v2/initialization),
[v2 authentication](https://agentclientprotocol.com/protocol/v2/authentication).

When the agent advertises the v2 `session` capability, `session/list`,
`session/close`, and `session/resume` are available. Request full history with
`replayFrom: {"type":"start"}`.
Stage the target session while a switch is pending and preserve the displayed
conversation if the switch fails. For a requested replay, `replay_complete`
marks the history boundary. The current foreground snapshot follows it and
precedes the successful resume response. Apply that snapshot when adopting
the target session, including a resumed session that is already running or
waiting for user action. A resume without replay still supplies a snapshot.
[Current session handling](../src/acp_v1.cpp), [v2 session setup](https://agentclientprotocol.com/protocol/v2/session-setup).

## Prompt and transcript state

The v1 client enters `Running` on submission, echoes the draft into the
transcript, and returns to `Ready` on the prompt response. Model v2 prompt
acceptance and foreground activity independently. A successful prompt response
identifies the inserted message with `messageId`. The echo, output, and final
`state_update` can arrive before that response. Track the pending submission
by RPC ID, display the agent's user message once by `(sessionId, messageId)`,
and drive foreground activity from `state_update`. A pre-insertion rejection
comes through the prompt response. A failure after insertion is reported with
the idle state. Allow multiple outstanding submissions during foreground work.
The agent decides when each follow-up is inserted. Track cancellation against
the requests sent before `session/cancel` while processing later submissions
independently.
[Current turn handler](../src/acp_v1_turn.cpp), [v2 prompt lifecycle](https://agentclientprotocol.com/protocol/v2/prompt-lifecycle).

Use session-scoped message and tool IDs to find earlier transcript entries
when updates interleave. The current transcript only merges a message chunk
with the last entry. For v2, leave omitted fields untouched, clear fields set
to `null`, replace supplied values, and append chunks to their entries. Apply
`_meta` objects by top-level key. Finish foreground cancellation on the
agent's idle state and dismiss the affected permission or elicitation on
`$/cancel_request`. Background updates and their interactions can continue
while the foreground is idle. Apply repeated state snapshots idempotently and
show a generic busy state for unrecognized foreground state values.
[Current transcript](../src/tui_transcript.cpp), [v2 tool calls](https://agentclientprotocol.com/protocol/v2/tool-calls),
[v2 request cancellation](https://agentclientprotocol.com/protocol/v2/cancellation).

## Implementation order

1. Add negotiation fixtures for v1, v2, v1 fallback with a new connection,
   `-32022`, and malformed initialization. Add the v2 session setup, prompt,
   and message handlers for a text conversation. Exercise prompt acceptance
   before and after completion, an echo arriving first, pre-insertion
   rejection, failure after insertion, and a disconnect with an unanswered
   prompt. Keep an unanswered submission visible as uncertain and let the
   user decide whether to retry it.
2. Add list, close, resume, and replay. Test empty replay, replay failure,
   live updates arriving across the replay boundary, and state snapshots for
   resumed work. Add permission subjects and request-scoped cancellation.
   Test that repeated idle updates and late replies leave state consistent
   and that cancelling foreground work leaves background interactions active.
3. Map existing sign-in, forms, usage, config options, commands, plans, and
   attachments to v2 DTOs. Review MCP presets at the v2 boundary. Stdio entries
   require a `type` and an absolute command, HTTP and stdio require separate
   capability checks, and v2 removes the SSE transport. Reuse the preset file
   format and report incompatible entries when opening a v2 session. Validate
   the resulting opt-in workflow against a deterministic stdio peer and
   `codex-acp`, alongside the v1 suite. Agent terminal output and child-session
   display can be evaluated after that workflow.
   [v2 migration guide](https://agentclientprotocol.com/protocol/v2/migration).

## Verification

Direct stdio probes negotiated ACP v1 and v2 with `codex-acp` 2.8.0 in
separate processes. The v2 probe exercised text prompts and observed
`replay_complete` followed by the foreground snapshot before the
`session/resume` response.

Terminal tests with the same adapter exercised creating, listing, closing,
and reopening a conversation, including replay after an agent restart.
They also exercised reasoning effort changes, context usage display, slash
command discovery, prompts with text file and image attachments, and
foreground cancellation.
Deterministic tests cover pagination, session deletion, failed and
incomplete replay, and capability-dependent image support.
