# Design

mitten starts one agent process and opens one ACP v1 session in the current
working directory. Prompts contain text. The transcript and any outstanding
permissions are held in memory.

## Components

| Component | Responsibility |
| --- | --- |
| `agent_config` | Read YAML or JSON presets and validate the command, arguments, and environment before launch. |
| `stdio_transport` | Start the subprocess, frame messages by newline, and exchange queued input and output on a worker thread. |
| `json_rpc` | Decode and validate JSON-RPC envelopes. Encode requests, notifications, and responses with typed parameters and results. |
| `acp_v1` | Negotiate the version, open the session, and handle turns, tool updates, slash commands, authentication, and permissions. |
| `tui` | Edit prompts, render the transcript and connection status, scroll history, and collect permission decisions. |

The transport starts the agent directly with `posix_spawnp`. Each command-line
argument reaches the agent as a separate argument. Preset environment values
are applied to the child. The worker uses nonblocking
pipes for stdin, stdout, and stderr. When stdout produces complete messages,
the worker posts an FTXUI event. The UI thread drains the queue, processes the
ACP messages, and updates the view. When the agent disconnects, the transcript
shows the exit status and the captured tail of stderr.

On exit, mitten gives queued messages a short interval to reach the agent and
closes stdin. It then signals the agent's process group and reaps the child.
The transport limits each JSON-RPC message to 8 MiB and bounds its pending
queues.

## Protocol and session state

Glaze decodes the JSON-RPC envelope first. The method or session-update tag
selects a typed DTO for the fields mitten uses. Raw JSON is retained for
deferred decoding and for the agent's tool input, whose schema varies by tool.
Glaze maps the C++ member names to the case used by the ACP v1 wire format.

The client requests protocol version 1 and advertises the capabilities it
implements. It requires the agent to select version 1 before it opens a
session. Both `session/new` and `session/load` include the preset's configured
MCP servers. Updates for other session IDs are ignored. Early updates
are buffered during `session/new` and applied once the agent returns the
matching session ID.

With `--resume`, the client checks the agent's `loadSession` capability before
calling `session/load`. The client buffers replayed updates for the requested
session and publishes them after a successful response. Replay includes user
messages. Live user prompts are displayed when submitted.

mitten allows one prompt at a time. `session/cancel` moves the turn to
`Cancelling`, marks unfinished tools as cancelled, and answers pending
permission requests with the `cancelled` outcome. The UI resumes accepting
prompts when the agent finishes the cancelled turn. Permission requests retain
the agent's JSON-RPC ID and the options it supplied.

ACP v2 would require a separate protocol implementation. The subprocess
transport and JSON-RPC envelope code have no dependency on ACP session methods.
The current UI calls the v1 client directly. Its transcript consumes message
and tool events, and its permission view consumes the pending request.

For the wire contract, see the [ACP v1 schema](https://github.com/agentclientprotocol/agent-client-protocol/blob/main/schema/v1/schema.json)
and [stdio transport specification](https://agentclientprotocol.com/protocol/v1/transports).
