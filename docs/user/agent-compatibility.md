# ACP agent compatibility

[Launch an agent](../../README.md#launch-an-agent) ·
[Choose an ACP version](usage.md#choose-an-acp-version)

## Observed behavior

Checked on 2026-11-26 with Mitten 0.1.0 at `a55b80e` on macOS 15.7.3.
Each run used a fresh working directory and the adapter's existing sign-in
state. The table records the last completed step when sign-in blocked a run.
These observations apply to the listed versions and environment. For
current client capabilities, see the [technical specification](../technical/specification.md#acp-support).

| Agent and version | Requested → negotiated ACP | Session creation and listing | Prompt and reopen |
| --- | --- | --- | --- |
| Codex ACP 2.9.0 | 1 → 1 | Created and listed sessions | Read an inline file mention and completed the turn. A fresh process replayed the reply with `session/load`. |
| Codex ACP 2.9.0 | 2 → 2 | Created and listed sessions | Read an inline file mention and completed the turn. A fresh process replayed the reply with `session/resume` and delivered `replay_complete`. |
| Claude Agent ACP 0.112.0 | 1 → 1 | Created and listed sessions | The prompt returned authentication required (`-32000`). Reopen remains untested. |
| Claude Agent ACP 0.112.0 | 2 → 2 | Created and listed sessions | The adapter accepted the prompt. The turn then ended with authentication required (`-32000`) in `state_update`. Reopen remains untested. |
| Gemini CLI 0.43.0 | 2 → 1 | Mitten started a fresh v1 connection. Session creation returned authentication required (`-32000`). | Listing, prompts, and reopen remain untested. |

The protocol defines the v2-to-v1 negotiation path and separates prompt
insertion from foreground completion in v2. The Gemini fallback and Claude
v2 prompt acknowledgement follow these paths. The authentication responses
describe the sign-in state in this test environment. Sign-in itself remains
untested in these runs. See [ACP initialization for v1](https://agentclientprotocol.com/protocol/v1/initialization),
[ACP initialization for v2](https://agentclientprotocol.com/protocol/v2/initialization), and
[Mitten's v2 prompt handling](../technical/acp-v2.md#deliver-a-prompt-and-follow-foreground-work).

## Advertised capabilities

These capabilities come from each adapter's `initialize` reply. A capability
can require a separate test of the corresponding operation. The ACP v2
session baseline includes list, resume, and close when the agent advertises
session support.

| Agent and ACP | Optional session operations | Prompt content | MCP transports |
| --- | --- | --- | --- |
| Codex v1 | Load, resume, list, close, delete, fork, title, system prompt, additional directories | Image, embedded context | HTTP, ACP |
| Codex v2 | Delete, fork, title, system prompt, additional directories | Image, embedded context | Stdio, HTTP, ACP |
| Claude v1 | Load, resume, list, close, delete, fork, title, status, session options, system prompt with override, additional directories | Image, embedded context | HTTP, SSE, ACP |
| Claude v2 | Delete, fork, title, status, session options, system prompt with override, additional directories | Image, embedded context | Stdio, HTTP, ACP |
| Gemini v1 | Load | Image, audio, embedded context | HTTP, SSE |

The v1 MCP column shows the transports explicitly advertised in
`mcpCapabilities`. ACP v1 requires stdio MCP support as part of session
setup.

Codex and Claude advertised v1 sign-out and auth status. Claude listed
terminal sign-in methods for v1 and zero methods for v2. Codex listed
agent sign-in methods in v2. The Codex and Gemini v1 descriptors omitted
a method type.

All prompted runs showed the adapter's model and mode categories in the
session setup reply. Codex also returned reasoning effort, speed, and
collaboration mode. Claude returned reasoning effort, speed, and model
configuration. Changing settings remains untested. The November 26 runs also left images, audio, embedded content, MCP servers,
extra directories, permissions, elicitation, cancellation, background work,
close, delete, and fork untested. See the separate permission observations
below for subsequent checks.

Claude v1 additionally advertises the adapter-specific
`_meta.claudeCode.promptQueueing` extension. Treat it as adapter metadata.
Mitten enables follow-up prompts using its ACP v2 implementation.
Mitten's v2 preview also has client-side limits for authentication and
session setup, even when an adapter advertises additional capabilities.
See [v2 client limits](../technical/acp-v2.md#shared-features-and-v1-only-operations)
and the [ACP v1 session setup specification](https://agentclientprotocol.com/protocol/v1/session-setup).

### ACP v2 permission requests

The [permission tests](../technical/acp-v2.md#verification) use mock agents
to check approval, rejection, withdrawal, and routing across buffers.
In a Linux check on 2026-11-28, Claude Agent ACP 0.113.0 negotiated v2 and
opened a session. Its prompt ended with authentication required before it
sent a permission request. Codex ACP 2.12.1 stopped during initialization
because its app-server state directory was read-only.

In a later macOS 15.7.3 check, Codex ACP 2.9.0 in read-only mode sent a v2
`session/request_permission` with a `tool_call` subject for a write to a
temporary file. Escape returned `cancelled`, and the file was not created.
These observations do not establish real-adapter approval or rejection
coverage. The client revision for these additional checks is not recorded
in this document; do not attribute them to the November 26 baseline.

## Repeat the checks

Use the adapter versions in the table. Check the client with
`mitten --build-info` and the adapter with its `--version` option. For an
end-to-end prompt test, sign in through the adapter's supported flow before
launching Mitten. Use a fresh working directory and a file with a known
string.

```sh
cd "$(mktemp -d)"
printf '%s\n' 'ORCHARD-527' > fixture.txt
```

Run one of the commands from that directory.

```sh
mitten --acp-version 1 --protocol-log=codex-v1.log -- codex-acp
mitten --acp-version 2 --protocol-log=codex-v2.log -- codex-acp
mitten --acp-version 1 --protocol-log=claude-v1.log -- claude-agent-acp
mitten --acp-version 2 --protocol-log=claude-v2.log -- claude-agent-acp
mitten --acp-version 2 --protocol-log=gemini.log -- gemini --acp
```

1. Check the `initialize` response for the negotiated version and capability
   fields. If the agent selects v1 after a v2 offer, check for a new
   connection generation and a v1 `initialize` request.
2. When the session opens, ask the agent to read the test file and reply
   with its contents. Use `@` completion to insert `fixture.txt` into the
   prompt. Check the `resource_link` block, the reply, and the turn's final
   status. For v1 check the `session/prompt` reply. For v2 also check the
   idle `state_update`.
3. Open the saved session catalog with `C-x C-f`. Check for a successful
   `session/list` response if the agent supports listing.
4. To test replay across processes, note the session ID in `session/new`,
   quit with `C-x C-c`, and relaunch from the same directory with the same
   adapter and `--resume ID` before `--`. Check that the prior reply appears
   in the transcript. On v2, check the replay marker and live state as well.
5. If a request or turn reports an authentication error, record the stage
   and error code. Record any remaining steps as untested.

Protocol logs can include sensitive information. Use synthetic data for
the checks and follow the [protocol log guidance](usage.md#check-the-build-and-protocol-log)
before sharing observations.

For client regressions, the [CTest suite](../../tests/CMakeLists.txt) covers
ACP version fallback, inline file mentions, and replay with mock agents.
See [ACP v2 verification](../technical/acp-v2.md#verification) for related cases.

## Adapter references

- [Codex ACP 2.9.0 release](https://github.com/agentclientprotocol/codex-acp/releases/tag/v2.9.0)
- [Claude Agent ACP 0.112.0 release](https://github.com/agentclientprotocol/claude-agent-acp/releases/tag/v0.112.0)
- [Gemini CLI ACP mode](https://geminicli.com/docs/cli/acp-mode/)
