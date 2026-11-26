# Mitten technical specification

This specification describes the current behavior of the Mitten client.
Agent-controlled features depend on the negotiated ACP version and the
agent's capabilities. See the [architecture](architecture.md) for component
ownership and concurrency, and the [usage guide](../user/usage.md) for
commands and shortcuts.

## Startup and configuration

- Interactive use requires a foreground terminal on standard input and
  standard output. Mitten launches a local ACP adapter and exchanges
  newline-delimited JSON-RPC with it over stdio. Build and test coverage is
  documented in the [project README](../../README.md).
- Launch with a named preset or pass the executable and its arguments
  after `--`. Each argument is preserved. Explicit commands use shared
  connection mode. Presets can also supply environment overrides and
  choose per-session mode.
- Application settings come from `config.yml`. Preset lookup considers
  `config.yaml`, `config.yml`, and `config.json` in that order, skipping a
  `config.yml` that contains only application settings. A parse error or
  unknown preset in the selected file ends lookup. Command-line ACP
  options override the configured version, and `--no-prompt-history`
  disables persistent prompt history for that launch.

[Configuration reference](../user/configuration.md) ·
[CLI and settings](../../src/main.cpp) ·
[Preset lookup](../../src/agent_config.cpp)

## ACP support

ACP v1 is the default. ACP v2 is an opt-in preview. If a v2 initialize
reply selects v1, Mitten starts a fresh child and initializes it with v1.
An RPC error or invalid v2 initialize result fails setup.

| Behavior | ACP v1 | ACP v2 preview |
| --- | --- | --- |
| Reopen a saved session | Prefer `session/load` for history. A negotiated `session/resume` without replay preserves an existing local transcript. | Request full replay. Replacing history requires a successful resume result after one `replay_complete` marker and a valid current state update. |
| Send prompts | One outstanding prompt per session. The transcript shows the submitted text locally and the RPC reply settles the turn. | Follow-ups can be submitted during a turn. The RPC reply acknowledges insertion, the agent's `user_message` supplies the transcript entry, and foreground state determines turn progress. |
| Agent questions | Tool permissions and supported form or URL elicitation. | Session-scoped and request-scoped form or URL elicitation. |
| Authentication | Mitten can use the agent's advertised sign-in and sign-out methods. Terminal sign-in requires an eligible command. | Sign in with the agent directly. |
| Session options | Preset MCP servers, system prompts, and additional directories depend on the applicable capability or transport. | Session setup rejects presets with these v1-only options. |
| Activity | Session updates include messages, thoughts, and tool calls. | Updates also describe terminals, subagents, and background work. Stopping an activity requires its advertised cancellation capability. |

Both versions support agent-reported plans, usage, session metadata, notices,
compaction, session settings, and slash commands. When creating a session,
Mitten applies preset agent settings with the model first. Reopening uses
the saved settings.

[ACP v2 preview](acp-v2.md) ·
[ACP v1 session setup](../../src/acp_v1.cpp) ·
[Observed adapter compatibility](../user/agent-compatibility.md)

## Sessions and recovery

- Each buffer has its own working directory, draft, queued attachments, and
  view state. Switching buffers leaves the other sessions running. Relative
  file paths and external editor and pager commands use the owning buffer's
  directory. The Mitten process keeps its startup directory.
- Shared mode can run several sessions on one initialized child. The
  agent schedules their work. Per-session mode launches and initializes
  a separate child for each conversation. Opening saved history on a fresh
  child requires agent support for that session.
- The saved-session catalog requires listing support. It can filter by
  directory and search the pages already loaded by title, directory, or
  session ID. Opening an already attached session selects its existing
  buffer. A failed reopen preserves the prior transcript and saved target.
- Closing an idle buffer keeps saved history. Mitten uses remote close when
  available for an attached, ready session and keeps the buffer open if the
  agent rejects the request. A local detach removes the buffer. Closing a
  dedicated buffer stops its child. Deleting saved history is a separate,
  capability-gated operation and requires closing an attached buffer first.
- Restart and terminal sign-in can replace a connection. Other buffers
  on the old shared connection remain readable and disconnected.
  Disruptive operations check for pending work across that connection.
  A confirmed forced restart or a restart of a stopped child can interrupt
  that work. A manual reopen keeps the local buffer and draft.
- A disconnect can leave prompt delivery uncertain. Mitten retains
  unsettled submissions in memory for explicit retry in their original
  session. A v2 retry resends the original idempotency key. The agent may
  execute the prompt again if it no longer remembers the key.

[Session lifecycle](session-lifecycle.md) ·
[Recovery commands](../user/usage.md#sign-in-and-recover-connections)

## Timeouts and resource limits

| Operation or data | Limit and behavior |
| --- | --- |
| Session creation, load, resume, and ACP agent sign-in | 120 seconds. A timeout retires the affected connection. |
| Other control requests | 30 seconds. A timed-out session list fails only that query. Other expired control requests retire the connection. |
| Prompt and foreground cancellation | Prompts have no request deadline. Mitten reports stalled cancellation after 10 seconds and still accepts a late completion. A stopped child pauses its control deadlines. |
| Stdio frame | 8 MiB per JSON-RPC message. |
| Early session updates | At most 65,536 updates and 64 MiB of session IDs and update payloads per open. Overflow fails the open and discards staged updates. |
| Embedded images | Up to 4 MiB per source file and 6 MiB of total encoded image data per prompt, within the frame limit. |
| Prompt snippets | Up to 8 MiB each for the source and the expanded text. |
| Persistent prompt history | Up to 500 entries and 256 KiB of prompt text. A prompt over 32 KiB is excluded from the archive and remains eligible for in-memory recall. |
| ACP v2 terminal output | Up to 256 KiB of recent plain text per terminal activity. |
| Transcript retention | Ordinary transcript history and unread transcript events have no aggregate size cap. Compaction entries preserve prior displayed history. |

[Request deadlines](../../src/agent_connection.hpp) ·
[Replay limits](../../src/acp_v1.cpp) ·
[Transport](../../src/stdio_transport.hpp) ·
[Transcript measurements](transcript-benchmark.md)

## Prompts, views, and local data

Inline file mentions resolve to resource links at submission. A path
that cannot be resolved stays in the prompt text. Explicit attachments
follow the prompt, with supported images embedded when the agent
advertises image input. Workspace completion uses tracked and unignored
untracked files in Git worktrees and falls back to nonhidden paths when
Git cannot list the workspace. An explicit path can reach ignored files.

Each buffer keeps its own transcript detail level and scroll position.
Transcript search matches the displayed rows, including expanded details,
and ignores case for ASCII letters. The tool browser exposes retained
output beyond the inline preview.

The agent manages saved sessions. Local persistent prompt recall stores
sent prompt text by default. Mitten creates the archive with owner-only
permissions. The optional protocol log appends raw frames with their
directions and connection generations. Mitten rejects unsafe log files,
including files with extended ACLs on macOS.

[Prompts and attachments](../user/usage.md#write-and-send-prompts) ·
[Prompt history settings](../user/configuration.md#prompt-history) ·
[Protocol logging](../user/usage.md#check-the-build-and-protocol-log)
