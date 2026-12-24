# Mitten technical specification

This specification describes the Mitten client's observable behavior,
capability requirements, and limits.
Agent-controlled features depend on the negotiated ACP version and the
agent's capabilities. See the [architecture](architecture.md) for component
ownership and concurrency, and the [usage guide](../user/usage.md) for
commands and shortcuts.

## Supported terminal size

The minimum supported terminal size is 80 columns by 24 rows, inclusive. A
terminal is outside the supported range if either dimension is below its
minimum. Below this size, layout, visibility, and usability are unspecified.
Mitten shows no warning, performs no minimum-size check, does not refuse to
start, and has no dedicated fallback layout. Rendering defects that occur only
below the boundary are not bugs.

This is a UI boundary only. Request identity validation, authorization guards,
and other safety invariants hold at every size, including while the terminal
resizes.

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
- `--prompt-file PATH` reads an initial prompt to EOF before the agent
  starts, including from FIFOs and `/dev/fd/N` paths. A read failure exits
  before the agent starts or the screen changes. Blank input leaves the
  startup unchanged. Otherwise the text becomes the startup buffer's draft,
  which is read-only while automatic submission is pending. The draft is
  sent once through the ordinary prompt path when the session that buffer
  creates or resumes first accepts prompts. If startup fails, the agent
  stops, the buffer opens a different session first, or the submission is
  refused, automatic submission is cancelled and the text stays in the
  editable draft. It is never sent to another buffer or resent after a
  reconnect. Closing the buffer uses the ordinary draft-discard confirmation,
  and submission waits until the user keeps or discards the draft.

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
| Session options | Nonempty system prompts and workspace roots require `sessionCapabilities.systemPrompt` and `sessionCapabilities.additionalDirectories`, respectively. Preset MCP servers over HTTP or SSE require support for that transport. | Nonempty system prompts and workspace roots require `session.systemPrompt` and `session.additionalDirectories`, respectively. A preset with MCP servers fails setup. |
| Activity | Session updates include messages, thoughts, and tool calls. | Updates also describe terminals, subagents, and background work. Stopping an activity requires its advertised cancellation capability. |

Both versions support agent-reported plans, usage, session metadata, notices,
compaction, session settings, and slash commands. Client-set session titles
use `session/set_title` when the agent advertises an object at
`agentCapabilities.sessionCapabilities.title` (v1) or
`capabilities.session.title` (v2). When creating a session,
Mitten applies preset agent settings with the model first. Reopening uses
the saved settings.

Account quota is connection state, separate from session context usage and
cost. When the agent advertises an object at `agentCapabilities.quota` (v1)
or `capabilities.quota` (v2), `M-x quota` sends `quota/status` without a
session parameter. Buffers on the same connection share one snapshot and one
pending request. Each `quota/status` result and `quota/status_update`
notification replaces the snapshot in receipt order. The connection owns the
pending read, so closing the buffer that asked does not cancel it. Mitten
keeps the agent's pool and meter order, skips invalid pool and meter items,
including those without their required identifier or meter list, reads a
malformed optional value as unreported, and treats an unknown pool state as
unavailable. A snapshot without a `pools` array is rejected. A failed read
keeps the previous snapshot visible. While the quota view is open, Mitten
redraws it every 30 seconds so that reset countdowns and the snapshot age
stay current. Mitten does not poll, infer which model
a pool applies to, or fill in values the agent did not report. Without the
capability, Mitten sends no quota request and ignores the notification. A
`-32003` (Quota exceeded) error is reported like other agent errors.

[ACP v2 preview](acp-v2.md) ·
[Session settings](../../src/acp_session_config.cpp) ·
[ACP v1 session setup](../../src/acp_v1.cpp) ·
[Observed adapter compatibility](../user/agent-compatibility.md)

## Sessions and recovery

- Each buffer keeps its working directory, workspace roots, draft,
  attachments, transcript, and view state. Sessions continue when the user
  switches buffers. Shared mode uses one initialized child for several
  sessions. Per-session mode uses a dedicated child for each conversation.
- The switcher lists open sessions in opening order. It groups saved sessions by normalized
  directory, with the invoking directory first and unknown directories last.
  Directory scope applies only to saved rows. Search matches open sessions
  and loaded saved pages by title, directory, or session ID.
  Opening an attached session selects its buffer. A failed reopen preserves
  its transcript and saved target. Creating a session selects its buffer
  during setup. If setup fails while it is shown, the view returns to the
  invoking buffer or the switcher with the error.
- Session creation and explicit reopening use the preset's literal or
  snippet-based system prompt unless the user selects another snippet or
  omits the prompt for that open. Mitten sends instructions in append mode.
  See [open and restore a buffer](session-lifecycle.md#open-and-restore-a-buffer)
  for validation and reuse during connection recovery.
- Closing a buffer keeps saved history. A rejected remote close leaves the
  buffer open. Deleting saved history requires agent support and a session
  with no open buffer or pending open.
- Renaming sends a title for an open or saved session without loading it and
  without waiting for a turn to finish. Each session has at most one pending
  rename. Mitten applies the title returned by the agent to buffers and loaded
  catalog rows for the same session, matched by connection or directory, and
  reports the outcome after the switcher closes or the session opens. A
  failure keeps the confirmed title. Mitten does not store titles locally.
- Restart and terminal sign-in can replace a shared child, leaving its other
  buffers readable and disconnected. A forced restart or a restart of a
  stopped child can interrupt active work. A manual reopen keeps the local
  buffer and draft.
- Mitten keeps prompts with uncertain delivery in memory for explicit retry
  in the original session. A retry can repeat agent work even when it reuses
  the original v2 idempotency key.

See [Session lifecycle](session-lifecycle.md) ·
[Recovery commands](../user/usage.md#sign-in-and-recover-connections)

## Timeouts and resource limits

| Operation or data | Limit and behavior |
| --- | --- |
| Session creation, load, resume, and ACP agent sign-in | 120 seconds. A timeout retires the affected connection. |
| Other control requests, including `initialize` | 30 seconds. Expiry of `session/list`, `session/options`, `session/set_title`, `session/set_config_option`, or `quota/status` fails only that request. Other expired control requests retire the connection. |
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
[Replay limits](../../src/acp_session.cpp) ·
[Transport](../../src/stdio_transport.hpp) ·
[Transcript measurements](../benchmarks/transcript-benchmark.md)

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

See [TUI presentation rules](tui.md#presentation-rules) for prompt layout,
timing, terminal colors, and view behavior.

The agent manages saved sessions. Local persistent prompt recall stores
sent prompt text by default. A worker accesses the owner-only archive.
Optional protocol logs contain raw ACP content. Internal diagnostic snapshots
and event trace exports carry local IDs, counts, and categories.

A scheduled prompt is an in-memory, one-shot submission for one buffer and
the session ID it showed when scheduled. The UI removes the entry before
submitting it through the ordinary prompt submission command, so it is sent
at most once. The command carries an idle precondition that the executor
checks against the live session in the same operation: the buffer must
still show the same session ID and be ready, with no pending permission or
question and a running connection. ACP v2 follow-ups during a turn are
therefore refused for scheduled prompts but stay available to typed ones.
A refused submission is reported in the buffer and is not retried. Closing
the buffer or quitting cancels it. Due times are instants on the system
clock resolved from local wall time. An explicit date with a time that the
local zone skips is rejected, while `HH:MM` resolves to the next day on
which that time exists. A repeated local time resolves to its earliest
future occurrence. The form shows the resolved instant with its zone
abbreviation and keeps it until confirmation. The UI timer checks due times on each tick.

[Prompts and attachments](../user/usage.md#write-and-send-prompts) ·
[Scheduled prompts](../user/usage.md#schedule-a-prompt) ·
[Prompt history settings](../user/configuration.md#prompt-history) ·
[Protocol log schema](diagnostics.md#protocol-log) ·
[Using protocol logs](../user/usage.md#check-the-build-and-protocol-log)
