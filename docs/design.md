# Mitten design

Mitten is a terminal client that runs ACP agents as child processes over
stdio. One TUI can show several conversations, each with its own working
directory and local buffer. The session manager keeps processing agent
output and questions while the user views another buffer or uses an
external editor.

- [Concurrent sessions](multi-session-design.md) covers connection modes,
  routing, and session recovery.
- [ACP v2 preview](acp-v2.md) covers negotiation, replay, prompt delivery,
  and background activity.
- [Multi-session review history](multi-session-implementation-issues.md)
  maps past findings to regression tests.
- [Usage](usage.md) covers commands and configuration.

## Components and ownership

```mermaid
flowchart TB
    UI["TUI"]
    Manager["SessionManager"]
    Session["Session"]
    Connection["AgentConnection"]
    Transport["StdioTransport"]
    Agent["ACP agent child"]

    UI <-->|"Commands and publications"| Manager
    Manager -->|"Dispatch by handle"| Session
    Session -->|"Send requests"| Connection
    Manager -->|"Drain framed input"| Connection
    Transport -.->|"Frame ready"| Manager
    Connection <-->|"JSON-RPC"| Transport
    Transport <-->|"stdio"| Agent
```

| Component | Owns |
| --- | --- |
| [TUI](../src/tui.hpp) | Buffer selection, drafts, attachments, prompt history, unfinished form input, transcript layout, and terminal handoff |
| [SessionManager](../src/session_manager.hpp) | Local handles, connection generations, open reservations, routing, and publications |
| [Session](../src/acp_v1.hpp) | Remote session state, effective settings, turns, interactions, uncertain submissions, and protocol events for both ACP versions |
| [AgentConnection](../src/agent_connection.hpp) | Transport, protocol version, agent capabilities, and outbound RPC IDs |
| [StdioTransport](../src/stdio_transport.hpp) | Child process, one worker thread, frame and write buffers, and the stderr tail |
| [TranscriptContent](../src/transcript_content.hpp) | Terminal-independent transcript model used by the session and TUI |

`main` reads Mitten settings and resolves a named preset or an explicit
command into an argument vector. A launch from a named preset retains its
name so the TUI can reload it on restart. `mitten_core` contains the
transport, protocol, session manager, and transcript model. The terminal
front end adds FTXUI and the executable uses CLI20. [Startup](../src/main.cpp),
[Preset loading](../src/agent_config.cpp), [Build targets](../CMakeLists.txt).

## One command and its updates

1. The TUI captures the selected buffer's handle and connection generation.
   A permission or elicitation answer also carries the sequence for that
   interaction.
2. The manager checks the target on its executor and delegates to the
   session. The connection records the owner and method of each outbound
   RPC so replies can return to the originating operation.
3. Workers queue complete incoming frames and wake the manager. An executor
   iteration can drain up to 64 frames for one generation and then run a
   queued command. This preserves wire order on each connection and lets
   commands proceed during busy streams.
4. The manager publishes an immutable snapshot with a revision and ordered
   transcript events. It can coalesce repaint notifications while preserving
   the accumulated events. A transcript reset supersedes earlier events
   when a replay replaces that transcript.

Only the manager executor mutates protocol state. The TUI can pause repaint
notifications during an external editor, pager, or terminal sign-in and
read accumulated changes when it resumes. Switching buffers changes the
view. An in-progress turn continues to receive output in its owning session,
and editor results go to the buffer that opened the editor.
[Manager executor and publication](../src/session_manager.cpp),
[Terminal handoff](../src/tui.cpp), [Buffer updates](../src/tui_sessions.cpp).

## Transport and shutdown

A frame is one newline-delimited JSON-RPC message. The worker caps frames at
8 MiB and bounds pending input and output. After a write failure, it rejects
new sends and briefly drains remaining output. The manager applies complete
frames queued ahead of a disconnect before publishing the connection failure.
Diagnostics identify the generation and include the child exit status and up
to 4 KiB of its final stderr when available.

`--protocol-log` serializes complete records across workers and labels them
with the generation and direction. On quit, Mitten detaches the UI subscriber,
stops admitting commands, stops and reaps its children, and joins the workers.
Stdio agents start in a separate POSIX session, with a fresh signal mask and
default job-control signal dispositions. Mitten reports when agents stop or
continue, and reports their exits separately. During shutdown it sends TERM and CONT to the process
group, then kills any remaining group members before reaping the leader.
Terminal sign-in, the editor, and the pager use Mitten's foreground terminal.

[Transport](../src/stdio_transport.cpp), [Shutdown](../src/session_manager.cpp).

## Where to verify behavior

| Layer | Test source |
| --- | --- |
| Framing, queueing, and child exit | [Stdio transport](../tests/stdio_transport_test.cpp) |
| Routing, connection recovery, and view-independent state | [Session manager](../tests/session_manager_test.cpp) |
| ACP message handling | [ACP v1](../tests/acp_v1_test.cpp), [ACP v2](../tests/acp_v2_test.cpp) |
| End-to-end buffer interactions | [Multi-session PTY scenarios](../tests/tui_multi_session_test.py), [CTest registration](../tests/CMakeLists.txt) |

To build and run the suite, see [Run the tests](../README.md#run-the-tests).
