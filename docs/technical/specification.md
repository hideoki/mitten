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
| Agent questions | Tool permissions and supported form or URL elicitation. | Session permissions with tool or command context and session-scoped or request-scoped form or URL elicitation. |
| Authentication | Mitten can use the agent's advertised sign-in and sign-out methods. Terminal sign-in requires an eligible command. | Sign in with the agent directly. |
| Session options | System prompts require `sessionCapabilities.systemPrompt`. Additional roots and preset MCP servers depend on the applicable capability or transport. | System prompts and additional roots require `session.systemPrompt` and `session.additionalDirectories`, respectively. |
| Activity | Session updates include messages, thoughts, and tool calls. | Updates also describe terminals, subagents, and background work. Stopping an activity requires its advertised cancellation capability. |

Both versions support agent-reported plans, usage, session metadata, notices,
compaction, session settings, and slash commands. When creating a session,
Mitten applies preset agent settings with the model first. Reopening uses
the saved settings.

[ACP v2 preview](acp-v2.md) ·
[ACP v1 session setup](../../src/acp_v1.cpp) ·
[Observed adapter compatibility](../user/agent-compatibility.md)

## Sessions and recovery

- Each buffer has a primary working directory, optional additional workspace
  roots, a draft, queued attachments, and view state. Relative paths, editor
  commands, pagers, and link openers use the owning buffer's primary directory.
  Switching buffers leaves other sessions running. Mitten keeps its startup
  directory.
- Shared mode can run several sessions on one initialized child. The
  agent schedules their work. Per-session mode launches and initializes
  a separate child for each conversation. Opening saved history on a fresh
  child requires agent support for that session.
- The saved-session catalog requires listing support. It can filter by
  directory and search the pages already loaded by title, directory, or
  session ID. Opening an already attached session selects its existing
  buffer. A failed reopen preserves the prior transcript and saved target.
- Session creation and explicit reopening use the preset's literal or
  snippet-based system prompt unless the user selects a snippet or chooses
  to omit the prompt for that operation. Mitten checks the negotiated
  capability before sending instructions in append mode. It keeps the
  effective prompt for connection recovery in memory.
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
| Workspace file index | A shared scan budget across roots of 20,000 paths, 4 MiB of path text, and 2 seconds. The scan checks the deadline between filesystem calls. A partial index still provides up to 100 fuzzy matches. |
| Persistent prompt history | Up to 500 entries and 256 KiB of prompt text, with a 32 KiB limit per archived prompt. The archive worker allows up to 128 queued jobs and unread replies combined and waits up to 2 seconds for the file lock. |
| Clipboard command | 3 seconds to accept the text and exit after launch. |
| Internal event trace | Disabled by default. Keeps the latest 512 recorded events in memory and counts overwrites and drops caused by lock contention. |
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
untracked files in Git worktrees and walks nonhidden paths when Git cannot
list a root. The primary directory uses relative matches. Matches in
additional roots use absolute paths. An explicit path can reach ignored
files.

Each buffer keeps its own transcript detail level and scroll position.
Transcript search matches the displayed rows, including expanded details,
and ignores case for ASCII letters. The tool browser exposes retained
output beyond the inline preview. The link picker dispatches HTTP(S) URLs,
directories, and local files to the configured opener or pager. Transcript
text can be copied through the configured clipboard command.

The prompt header shows the buffer's directory, Git branch, and reported
context usage. The prompt marker occupies the first visible input row and
continuation text uses the same indentation. The active buffer's draft stays
visible below pickers and dialogs when the terminal has room, while those
views handle input. The settings and echo lines stay at the bottom as the
draft grows. The settings line uses the selected preset or agent name and
resolves setting labels from the reported categories and current choices.
Available width determines which optional fields fit.
The echo line keeps the duration of the last measured turn for the buffer.

Ordinary reply text and tool action labels use the terminal's default
foreground. The settings and echo lines use the terminal's default foreground
and background. User messages and pinned prompt previews use paired foreground
and background colors with 256 colors or more, and the terminal defaults with
a smaller palette. Prefix hints appear in a bordered overlay. Selection and
search matches use reverse video. A nonempty `NO_COLOR` disables palette colors
while preserving emphasis, selection, and animation.

The agent manages saved sessions. Local persistent prompt recall stores
sent prompt text by default. A worker accesses the owner-only archive.
The optional protocol log appends one JSON Lines record per complete frame.
Each record includes a UTC timestamp, connection generation, direction, and
the original message content. Mitten rejects unsafe log files, including
files with extended ACLs on macOS. Internal diagnostic snapshots and event
trace exports carry local IDs, counts, and categories and omit raw ACP content.

[Prompts and attachments](../user/usage.md#write-and-send-prompts) ·
[Prompt history settings](../user/configuration.md#prompt-history) ·
[Protocol log schema](architecture.md#protocol-log) ·
[Using protocol logs](../user/usage.md#check-the-build-and-protocol-log)
