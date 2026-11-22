# Design

mitten starts one agent process and displays one active ACP v1 session at a
time. On startup it creates or loads a session in the current working directory.
The user can then switch to a conversation listed by the agent. The transcript,
queued attachments, permission requests, and form answers are held in memory.

## Components

| Component | Responsibility |
| --- | --- |
| `agent_config` | Load Mitten settings from `config.yml`. Read YAML or JSON presets and validate the agent command, arguments, environment, and MCP server definitions. |
| `stdio_transport` | Start the subprocess, frame messages by newline, and exchange queued input and output on a worker thread. |
| `json_rpc` | Decode and validate JSON-RPC envelopes. Encode requests, notifications, and responses with typed parameters and results. |
| `acp_v1` | Negotiate capabilities, route JSON-RPC messages, and manage session and request state. |
| `acp_v1_turn` | Submit and cancel prompts, handle permission and form requests, and complete turns. |
| `acp_v1_updates` | Route session updates and apply message, tool, plan, context, settings, and metadata changes. |
| `prompt_attachment` | Resolve local files against the active working directory and prepare resource links or base64 image blocks. |
| `prompt_snippet` | Find saved prompts, collect placeholder definitions, and expand answers into draft text. |
| `elicitation` | Decode form schemas and validate answers before submission. |
| `line_diff` | Compare the lines in a tool's proposed edit, preserving final newlines. |
| `markdown_link` | Extract local file links and line numbers from inline Markdown. |
| `tui` | Own the FTXUI app and connect it to the transport and ACP client. Drain incoming frames, handle restart, and update view state. |
| `tui_auth` | List sign-in methods, review terminal launch details, and reconnect after interactive sign-in. |
| `tui_input`, `tui_commands`, `tui_form` | Route keyboard input in the active view and handle local commands, prompt editing, and form answers. |
| `tui_render`, `tui_transcript` | Lay out the terminal views, merge transcript events, and display tool details and diffs. |
| `tui_links` | Browse transcript links and hand the terminal to the pager for the selected file. |
| `tui_welcome` | Show startup shortcuts and offer recently active sessions while the prompt remains available. |

The transport starts the agent directly with `posix_spawnp`. Each command-line
argument reaches the agent as a separate argument. Preset environment values
are applied to the child. The worker uses nonblocking pipes for stdin,
stdout, and stderr. It queues complete stdout frames and invokes a callback
that posts an FTXUI event. The UI thread drains the queue, passes the frames
to the ACP client, and applies the resulting events to the view. The UI
processes any complete frames in a batch before handling its disconnect.
The transcript shows the exit status and up to the last 4 KiB of stderr for
a started process, including diagnostics written during shutdown.

On exit, mitten gives queued messages a short interval to reach the agent and
closes stdin. It then signals the agent's process group and reaps the child.
When a write fails, the transport rejects further sends and gives stdout a
short interval to finish delivering frames. It limits each JSON-RPC message
to 8 MiB and bounds its pending queues.

With `--protocol-log`, the transport appends raw inbound frames before
parsing and outbound frames after writing them to the agent. The JSON-RPC
envelope and transport code are independent of ACP session methods.

## Protocol and session state

Glaze decodes the JSON-RPC envelope first. The method or session-update tag
selects a typed DTO for the fields mitten uses. Raw JSON is retained for
deferred decoding and for the agent's tool input, whose schema varies by tool.
Glaze maps the C++ member names to the case used by the ACP v1 wire format.

The client requests protocol version 1 and advertises the capabilities it
implements. It requires the agent to select version 1 before it opens a
session. The client includes the preset's MCP servers in `session/new`,
`session/load`, and `session/resume` requests. During `session/new` the client
applies updates for the current session and buffers updates for other IDs
until the agent identifies the new session. It discards buffered updates for
unrelated sessions.

Agent-driven sign-in and sign-out use `authenticate` and `logout` on the
ACP connection. Terminal sign-in restores the terminal and starts a separate
process with the current agent invocation followed by the approved arguments
and environment overrides. A successful exit triggers initialization on a new
ACP connection.

The session browser uses `session/list` when the agent supports it. Both the
browser and `--resume` prefer `session/load` for agents that advertise
`loadSession` and use `session/resume` for agents that only advertise
`sessionCapabilities.resume`. During a switch the client continues applying
live updates to the active session while buffering updates for the target.
A successful switch replaces the displayed transcript, clears queued
attachments, and adopts the target's working directory. A failed switch
preserves the current conversation.

While waiting for `session/new`, `session/load`, or `session/resume`, the client
buffers up to 65,536 updates and 64 MiB of session IDs and update payloads.
Exceeding either limit fails the operation. Replay includes user messages.
The client displays live user prompts when you submit them.

The client advertises session notices and compaction support. Notices appear
as live transcript entries. Compaction updates and streamed summary blocks
patch the entry for their ID at its original position. Session metadata
updates apply to the active session. Omitted fields retain their values and
explicit nulls clear them.

mitten allows one prompt at a time. `session/cancel` moves the turn to
`Cancelling`, marks unfinished tools as cancelled, and answers pending
permission requests with the `cancelled` outcome. It also sends the `cancel`
action for outstanding elicitations and those received during cancellation.
The UI resumes accepting prompts when the agent finishes the cancelled turn.
Permission requests retain the agent's JSON-RPC ID and the options it supplied.

`Tui::make_client` binds the v1 client to the transport. The transcript
consumes message, tool, notice, and compaction events. The UI submits permission
selections and form values to the client, which replies with the original
JSON-RPC request ID.

Form validation checks required fields, choices, lengths, numeric bounds, and
supported string formats. Integer fields use signed 64-bit values throughout
editing and serialization. Agents can enforce additional string constraints
such as regular expression patterns when processing the answer.

For the wire contract, see the [ACP v1 schema](https://github.com/agentclientprotocol/agent-client-protocol/blob/main/schema/v1/schema.json)
and [stdio transport specification](https://agentclientprotocol.com/protocol/v1/transports).
