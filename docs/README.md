# Mitten documentation

Use the task index to find the relevant contracts, source files, and tests.
If the code and documentation disagree, check which claims describe current
behavior and which describe design requirements before changing either.

## User guides

| Document | Use it to |
| --- | --- |
| [Usage](user/usage.md) | Launch Mitten, manage sessions and prompts, inspect work, and recover after a disconnect. |
| [Configuration](user/configuration.md) | Configure agent presets, application settings, and external commands. |
| [Keybindings](user/keybindings.md) | Look up shortcuts and define custom bindings. |
| [Agent compatibility](user/agent-compatibility.md) | Review versioned observations with real adapters and reproduce the checks. |

## Technical references and task index

Read [architectural invariants](technical/architecture.md#architectural-invariants)
before modifying application code. Use the rows that match your change to
find more detail.

| Task | Start here | Source and verification |
| --- | --- | --- |
| Component ownership, threads, transport, framing, backpressure, shutdown | [Components](technical/architecture.md#components-and-ownership), [threads](technical/architecture.md#threads-and-synchronization), [transport](technical/architecture.md#protocol-and-transport) | [Transport](../src/stdio_transport.cpp), [frame queue](../libs/queues/include/mitten/byte_frame_queue.hpp), [transport tests](../tests/stdio_transport_test.cpp), [job-control PTY tests](../tests/tui_job_control_test.py) |
| Session state, opens, routing, deadlines, connection replacement | [Lifecycle](technical/session-lifecycle.md), [state ownership](technical/session-lifecycle.md#session-state-ownership), [limits](technical/specification.md#timeouts-and-resource-limits) | [Manager implementation](../src/session_manager_impl.hpp), [lifecycle operations](../src/session_manager_lifecycle.cpp), [routing](../src/session_manager_routing.cpp), [executor](../src/session_manager_executor.cpp), [wake queue](../libs/queues/include/mitten/unique_queue.hpp), [manager tests](../tests/session_manager_test.cpp), [wake queue tests](../tests/unique_queue_test.cpp) |
| Session snapshots, unread updates, and subscriber wakeups | [Components](technical/architecture.md#components-and-ownership), [synchronization](technical/architecture.md#threads-and-synchronization) | [Published types](../src/session_publication.hpp), [publication store](../src/session_publication_store.cpp), [store tests](../tests/session_publication_store_test.cpp) |
| ACP negotiation, DTOs, prompt and activity semantics | [ACP support](technical/specification.md#acp-support), [v2 wire behavior](technical/acp-v2.md) | [Session interface](../src/acp_session.hpp), [shared wire DTOs](../src/acp_wire.hpp), [agent connection](../src/agent_connection.cpp), [activity tracker](../src/activity_tracker.cpp), [patch fields](../src/acp_patch.hpp), [terminal text filter](../src/terminal_text_filter.hpp), [v1 tests](../tests/acp_v1_test.cpp), [v1 turn tests](../tests/acp_v1_turn_test.cpp), [v2 tests](../tests/acp_v2_test.cpp) |
| Session setup options, system prompts, workspace roots | [Open and restore a buffer](technical/session-lifecycle.md#open-and-restore-a-buffer), [session options](user/usage.md#set-session-options) | [Directory completion](../src/workspace_file_search.cpp), [session setup](../src/acp_session.cpp), [v1 setup](../src/acp_v1.cpp), [options form](../src/tui_sessions.cpp), [v1 setup tests](../tests/acp_v1_test.cpp), [v2 setup tests](../tests/acp_v2_test.cpp), [options PTY tests](../tests/tui_keybindings_test.py) |
| Permission and elicitation | [Interaction safety](technical/session-lifecycle.md#interaction-safety), [v2 permissions](technical/acp-v2.md#review-permission-requests) | [Turn handlers](../src/acp_turn.cpp), [v2 tools](../src/acp_v2_tools.cpp), [input dispatch](../src/tui_input.cpp), [form editor](../src/tui_form_editor.hpp), [form editor tests](../tests/tui_form_editor_test.cpp), [multi-session PTY tests](../tests/tui_multi_session_test.py) |
| Prompt editing, file mentions, attachments, snippets | [Prompt behavior](technical/specification.md#prompts-views-and-local-data), [usage](user/usage.md#write-and-send-prompts) | [Prompt preparation](../src/prompt_attachment.cpp), [prompt helpers](../src/prompt_snippet.cpp), [attachment tests](../tests/prompt_attachment_test.cpp), [snippet tests](../tests/prompt_snippet_test.cpp), [prompt PTY tests](../tests/tui_keybindings_test.py) |
| Prompt recall, history search, and persistent storage | [Archive limits](technical/specification.md#timeouts-and-resource-limits), [history settings](user/configuration.md#prompt-history) | [In-memory history](../src/prompt_history.cpp), [archive worker](../src/prompt_archive.cpp), [history and archive tests](../tests/prompt_history_test.cpp) |
| Scheduled prompts | [Prompt behavior](technical/specification.md#prompts-views-and-local-data), [usage](user/usage.md#schedule-a-prompt) | [Time parsing and schedule](../src/scheduled_prompt.cpp), [TUI submission](../src/tui_schedule.cpp), [schedule tests](../tests/scheduled_prompt_test.cpp), [scheduled prompt PTY test](../tests/tui_multi_session_test.py) |
| Local commands, keybindings, and input precedence | [TUI data flow](technical/tui.md#components-and-data-flow), [keybindings](user/keybindings.md) | [Command descriptors](../src/tui_commands.hpp), [information view](../src/tui_information.cpp), [quota view](../src/tui_quota.cpp), [quota view tests](../tests/tui_quota_test.cpp), [view context](../src/tui_view_context.hpp), [keybinding PTY tests](../tests/tui_keybindings_test.py) |
| Design or review a screen layout | [Visual design guidelines](technical/visual-design.md) | [Screen tool](technical/tui-check.md) |
| Choose, compose, or introduce a style role | [Styling policy](technical/styling-policy.md) | [Style mapper](../src/tui_style.cpp), [style tests](../tests/tui_style_test.cpp) |
| UI terminology, rendering, activity details, styles, and terminal handoff | [UI structure](technical/tui.md#ui-structure), [TUI reference](technical/tui.md) | [Activity presentation](../src/tui_tool_details.cpp), [style tests](../tests/tui_style_test.cpp), [transcript tests](../tests/tui_transcript_test.cpp), [external-terminal PTY tests](../tests/tui_external_terminal_test.py) |
| Startup, configuration, preset changes | [Startup](technical/specification.md#startup-and-configuration), [configuration](user/configuration.md) | [CLI](../src/main.cpp), [prompt file](../src/prompt_file.cpp), [preset loader](../src/agent_config.cpp), [configuration tests](../tests/agent_config_test.cpp), [prompt file tests](../tests/prompt_file_test.cpp) |
| Protocol logging | [Protocol log](technical/diagnostics.md#protocol-log) | [Transport](../src/stdio_transport.cpp), [protocol log tests](../tests/stdio_transport_test.cpp) |
| Vi mode | [TUI data flow](technical/tui.md#components-and-data-flow), [vi keys](user/keybindings.md#vi-mode) | [Draft engine](../src/vi_prompt.cpp), [vi input and rendering](../src/tui_vi.cpp), [engine tests](../tests/vi_prompt_test.cpp), [TUI tests](../tests/tui_app_test.cpp) |
| Debug snapshots and event traces | [Diagnostic snapshots and events](technical/diagnostics.md#diagnostic-snapshots-and-events) | [Debug views](../src/tui_debug.cpp), [event trace](../src/event_trace.cpp), [trace tests](../tests/event_trace_test.cpp), [debug view test](../tests/tui_app_test.cpp), [event trace PTY test](../tests/tui_keybindings_test.py) |
| Interactive UI verification with a mock agent | [TUI screen tool](technical/tui-check.md) | [Screen tool](../tools/tui_check.py), [mock scenarios](../tools/tui_check_agent.py), [focused tests](../tests/tui_check_test.py), [screen-layer tests](../tests/pty_screen_test.py) |
| In-process TUI interaction tests | [In-process TUI tests](technical/test-strategy.md#in-process-tui-tests) | [Harness](../tests/tui_harness.hpp), [application tests](../tests/tui_app_test.cpp), [application interface](../src/tui_app.hpp) |
| Reuse the queues in another CMake project | [Queue library](technical/architecture.md#queue-library) | [Target](../libs/queues/CMakeLists.txt), [external project check](../tests/queues_consumer/CMakeLists.txt) |
| Tests, CMake test discovery, CI | [Test strategy](technical/test-strategy.md), [screen and raw-byte assertions](technical/test-strategy.md#screen-and-raw-byte-assertions) | [Test registration](../tests/CMakeLists.txt), [PTY support](../tests/pty_support.py), [screen decoding](../tests/pty_screen.py), [test requirements](../tests/requirements.txt), [current workflow](../.github/workflows/tests.yml) |
| Scripted agents with controlled request timing | [Deterministic agent fixtures](technical/test-strategy.md#deterministic-agent-fixtures) | [Agent fixture](../tests/acp_fixture.py), [multi-session agent](../tests/multi_session_fixture.py), [fixture checks](../tests/acp_fixture_test.py) |
| Performance and resource retention | [Transcript resource usage](technical/architecture.md#transcript-resource-usage), [limits](technical/specification.md#timeouts-and-resource-limits), [benchmark records](#benchmark-records) | [Transcript benchmark driver](../benchmarks/transcript_bench.cpp), [manager latency driver](../benchmarks/manager_latency_bench.cpp) |

## Benchmark records

These measurements apply to the revisions, workloads, and environments
described in each record.

- The [long-running session benchmark](benchmarks/transcript-benchmark.md)
  records a reproducible workload and historical memory, rendering, and
  snapshot measurements.
- The [manager latency benchmark](benchmarks/manager-latency.md) records
  how long a command waits for the session manager executor under replay,
  streaming, deadline, and shutdown workloads.
- The [header dependency benchmark](benchmarks/header-dependencies.md)
  records clean and incremental build times and affected compile units.
- The [TUI support build benchmark](benchmarks/tui-support-build.md)
  records object counts and build times before and after the shared TUI
  sources moved into one library.

- The [CI performance record](benchmarks/ci-performance.md) records runner
  timings for serial and parallel CTest and the comparison behind running
  CI tests two at a time.

## Archive

Archived material is historical and non-authoritative.

- [ACP v2 schema review history](archive/acp-v2-schema-reviews.md)
- [Multi-session review history](archive/multi-session-implementation-issues.md)
- [Component boundary review](archive/component-boundary-review.md)
- [Test consolidation and CI proposals](archive/test-ci-proposals.md)

Use [GitHub Issues](https://github.com/hideoki/mitten/issues) for outstanding
work, [AGENTS.md](../AGENTS.md) for development rules, and
[the project README](../README.md#run-the-tests) for build and test commands.
