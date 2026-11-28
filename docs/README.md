# Mitten documentation

Start with the document that matches your task. Technical references define
the current implementation and design requirements. Use the source and
tests to verify behavior; a mismatch is a defect to investigate, not a
reason to silently change the contract.

## User guides

| Document | Use it to |
| --- | --- |
| [Usage](user/usage.md) | Launch Mitten, manage sessions and prompts, inspect work, and recover after a disconnect. |
| [Configuration](user/configuration.md) | Configure agent presets, application settings, and external commands. |
| [Keybindings](user/keybindings.md) | Look up shortcuts and define custom bindings. |
| [Agent compatibility](user/agent-compatibility.md) | Review versioned observations with real adapters and reproduce the checks. |

## Technical references

Each reference owns the detailed definitions within its scope. Other
documents should summarize them only when needed for context and link to
the authoritative section.

| Reference | Owns |
| --- | --- |
| [Architecture](technical/architecture.md) | Component boundaries, ownership, threads, synchronization, transport, and architectural invariants. |
| [Specification](technical/specification.md) | Externally observable behavior, supported capabilities, deadlines, and resource limits. |
| [Session lifecycle](technical/session-lifecycle.md) | Identities, states and operation eligibility, routing, interactions, open transactions, and recovery. |
| [ACP v2 preview](technical/acp-v2.md) | V2-specific negotiation, replay, prompt delivery, activities, and wire semantics. |
| [TUI](technical/tui.md) | Input dispatch, view state, publication consumption, transcript layout, styling, and terminal handoff. |
| [Diagnostics](technical/diagnostics.md) | Debug snapshot, event trace, and protocol log formats and boundaries. |
| [Test strategy](technical/test-strategy.md) | Test layer selection and verification; also includes the pending #44 CI proposal, explicitly marked as proposed. |

## Find references by task

Read [architectural invariants](technical/architecture.md#architectural-invariants)
before modifying application code. Then use the relevant sections below;
there is no need to load every technical reference for an isolated change.

| Task | Start here | Source and verification |
| --- | --- | --- |
| Ownership, threads, transport, framing, backpressure, shutdown | [Architecture](technical/architecture.md#threads-and-synchronization) | [Transport](../src/stdio_transport.cpp), [transport tests](../tests/stdio_transport_test.cpp), [job-control PTY tests](../tests/tui_job_control_test.py) |
| Session state, opens, routing, deadlines, connection replacement | [Lifecycle](technical/session-lifecycle.md), [limits](technical/specification.md#timeouts-and-resource-limits) | [Manager](../src/session_manager.cpp), [lifecycle operations](../src/session_manager_lifecycle.cpp), [manager tests](../tests/session_manager_test.cpp) |
| ACP negotiation, DTOs, prompt and activity semantics | [ACP support](technical/specification.md#acp-support), [v2 wire behavior](technical/acp-v2.md) | [Agent connection](../src/agent_connection.cpp), [v1 tests](../tests/acp_v1_test.cpp), [v1 turn tests](../tests/acp_v1_turn_test.cpp), [v2 tests](../tests/acp_v2_test.cpp) |
| Permission and elicitation | [Interaction safety](technical/session-lifecycle.md#interaction-safety), [v2 permission semantics](technical/acp-v2.md#review-permission-requests), [TUI](technical/tui.md) | [Turn handlers](../src/acp_v1_turn.cpp), [v2 tools](../src/acp_v2_tools.cpp), [multi-session PTY tests](../tests/tui_multi_session_test.py) |
| Prompt editing, file mentions, attachments, history, snippets | [Prompt behavior](technical/specification.md#prompts-views-and-local-data), [TUI](technical/tui.md), [usage](user/usage.md#write-and-send-prompts) | [Prompt preparation](../src/prompt_attachment.cpp), [TUI prompt](../src/tui_prompt.cpp), [test registrations](../tests/CMakeLists.txt) |
| Keybindings, rendering, style, terminal handoff | [TUI](technical/tui.md), [Keybindings](user/keybindings.md) | [Input](../src/tui_input.cpp), [transcript tests](../tests/tui_transcript_test.cpp), [keybinding PTY tests](../tests/tui_keybindings_test.py), [external-terminal PTY tests](../tests/tui_external_terminal_test.py) |
| Startup, configuration, preset changes | [Startup](technical/specification.md#startup-and-configuration), [Configuration](user/configuration.md) | [CLI](../src/main.cpp), [configuration](../src/agent_config.cpp), [test registrations](../tests/CMakeLists.txt) |
| Protocol logging, tracing, debug snapshots | [Diagnostics](technical/diagnostics.md) | [Transport](../src/stdio_transport.cpp), [event trace](../src/event_trace.cpp), [test registrations](../tests/CMakeLists.txt) |
| Tests, CMake test discovery, CI | [Test strategy](technical/test-strategy.md) | [Test registration](../tests/CMakeLists.txt), [current workflow](../.github/workflows/tests.yml) |
| Performance and resource retention | [Architecture constraints](technical/architecture.md#implementation-constraints), [limits](technical/specification.md#timeouts-and-resource-limits), benchmark records below | [Benchmark driver](../benchmarks/transcript_bench.cpp) |

## Benchmark records

These records are evidence for specific revisions and environments, not
current performance guarantees.

- [Long-running session benchmark](benchmarks/transcript-benchmark.md):
  reproducible workload and historical memory, rendering, and snapshot measurements.

CI measurement records and consolidation proposals remain in
[test strategy](technical/test-strategy.md) while [#44](https://github.com/hideoki/mitten/issues/44)
is open.

## Archive

Archived material is historical and non-authoritative.

- [Multi-session review history](archive/multi-session-implementation-issues.md)
- [Component boundary review](archive/component-boundary-review.md)

Use [GitHub Issues](https://github.com/hideoki/mitten/issues) for outstanding
work, [AGENTS.md](../AGENTS.md) for development rules, and
[the project README](../README.md#run-the-tests) for build and test commands.
