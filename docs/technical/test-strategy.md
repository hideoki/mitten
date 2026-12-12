# Test strategy and CI execution policy

This reference describes the implemented test layers, local verification,
and CI execution. Proposed changes and historical measurements live in
separate records, listed under [Not implemented](#not-implemented).

## Current CI

The [Tests workflow](../../.github/workflows/tests.yml) runs on pushes to
`main`, pull requests, and manual dispatches. Each of its two jobs
configures with CMake and Ninja and builds with `--parallel 2`. It runs
the registered tests two at a time with
`ctest --output-on-failure --no-tests=error --parallel 2`, selecting them by
[label](#ctest-labels) as follows. A manual dispatch can set the
`ctest-parallel` input to `1` to run the selection serially, for example to
check whether a failure depends on concurrent tests. The
[CI performance record](../benchmarks/ci-performance.md#parallel-ctest-on-ci-runners)
holds the measurements behind this setting.

| Trigger | Debian 13 | macOS 26 |
| --- | --- | --- |
| Pull request | Build, then `core` and `smoke` tests. | Build only. |
| Push to `main` | Build, then the full suite. | Build, then `core` and `platform-sensitive` tests. |
| Manual dispatch | Build, then the full suite. | Build, then the full suite. |

| Job | Runner | Notes |
| --- | --- | --- |
| Debian 13 | `ubuntu-24.04` with a `debian:13-slim` container | Installs CMake, g++, Git, Ninja, Python 3, and `python3-venv`. |
| macOS 26 | `macos-26` | Builds with `/usr/bin/clang++`. |

Both jobs create a virtual environment, install the pinned
[test requirements](../../tests/requirements.txt) into it, and configure with
`-DPython3_EXECUTABLE` set to its interpreter and `-DMITTEN_REQUIRE_PYTE=ON`.

### Path selection

A `changes` job decides whether a pull request runs the build jobs. It runs
them when the pull request changes `src/`, `tests/`, `cmake/`, `tools/`,
`benchmarks/`, `.github/`, or the root `CMakeLists.txt`. Changes outside those
paths, such as documentation, skip the Debian 13 and macOS 26 jobs. The jobs
report as skipped instead of being filtered at the workflow level, so required
checks do not stay pending. Pushes to `main` and manual dispatches always run
both jobs. A pull request also runs them when the file list is unavailable or
the `changes` job fails: they are skipped only when detection succeeds and
explicitly reports that no build input changed.

Whenever a new build input or top-level directory is introduced, review and
update the detection rules in the
[Tests workflow](../../.github/workflows/tests.yml).

Both jobs time out after 15 minutes. Python 3 enables the PTY registrations and Git
enables `Mitten.WorkspaceFileSearch`. The macOS-specific protocol log ACL
case runs only on macOS.

Before accepting a full run, confirm that CMake found Python 3, Git, and
pyte and that CTest lists the expected PTY cases. The configure step prints
`Mitten PTY tests: N (Python3 …, Git found: …, pyte: VERSION)`, and
`ctest --test-dir build -N -L pty` lists the registered cases. Without Python 3,
CMake warns and registers no PTY tests.

The tests that use [screen assertions](#screen-and-raw-byte-assertions) need
`pyte`, a test and developer dependency that Mitten does not use at run time:
`TestSupport.PtyScreen`, `Mitten.TuiCheck`,
`Mitten.MultiSession.DedicatedLifecycle`,
`Mitten.MultiSession.SwitcherRestart`,
`Mitten.MultiSession.BackgroundNotices`, the `Mitten.MultiSession.Matrix.*`
runs, and `Mitten.TranscriptDetails`. CMake registers them only when the
configured interpreter can import pyte. Otherwise it warns and names the
tests it skipped, or fails when `MITTEN_REQUIRE_PYTE` is on, as in CI. For a
local setup, see the [TUI screen tool guide](tui-check.md#setup).

### Merge rules and trade-offs

A pull request gets no automatic macOS test run, and Debian skips the PTY
tests outside `smoke`. Before merging a pull request, run the workflow
manually on the candidate branch and confirm that the run's commit SHA equals
the pull request head when it changes any of these areas:

- terminal I/O, key decoding, process or filesystem handling;
- build or toolchain configuration, test discovery, PTY fixtures, or the
  workflow's test selection;
- macOS-specific code;
- behavior whose regression test sits outside the default selection.

If the workflow cannot run on the revision, reproduce the full suite for it on
both supported platforms. The remaining pull requests rely on the Debian
`core` and `smoke` result. A regression outside that selection surfaces after
the merge, on the `main` push run.

## CTest labels

Every test carries one layer label. Select a layer with `ctest -L LABEL`, or
exclude one with `-LE LABEL`.

| Label | Tests |
| --- | --- |
| `unit` | GoogleTest cases outside the protocol and integration suites, including the TUI component tests, `AcpFixture.Controls`, the Python checks for the [scripted-agent fixture](#deterministic-agent-fixtures), and `TestSupport.PtyScreen`, which checks the shared screen layer against a scripted PTY child. |
| `protocol` | `JsonRpc.*` and suites beginning with `AcpV1` or `AcpV2`. |
| `integration` | `SessionManager.*`, `StdioTransport.*`, `ProtocolLog.*`, `PromptArchiveTest.*`, `PromptEditor.*`, and `Mitten.BuildInfo`. |
| `pty` | The Python PTY registrations that run the built executable, including `Mitten.TuiCheck`. |
| `core` | Every `unit`, `protocol`, and `integration` test. |
| `smoke` | `Mitten.PromptKeybindings`, `Mitten.MultiSession.DedicatedLifecycle`, `Mitten.MultiSession.Matrix.v2.shared`, `Mitten.AgentJobControl.restart`, and `Mitten.ExternalTerminal.editor-screen`. |
| `platform-sensitive` | `Mitten.AgentJobControl.*`, `Mitten.ExternalTerminal.*`, `Mitten.Spinner.braille`, `Mitten.Spinner.Monochrome`, `Mitten.MultiSession.Matrix.v2.shared`, `Mitten.PromptKeybindings`, `Mitten.TextInputKeybindings`, `Mitten.PrefixKeyHints`, `Mitten.PromptFile`, and `Mitten.TranscriptDetails`. |

[Registration](../../tests/CMakeLists.txt) assigns GoogleTest labels through
disjoint `TEST_FILTER` patterns, so each case is discovered once. It assigns
the PTY labels with test properties. Compare `ctest --show-only=json-v1`
before and after a change to registration.

## Test responsibilities

| Layer | Responsibility | Current examples |
| --- | --- | --- |
| Unit and component | Exercise a focused interface with controlled inputs. Use temporary files or an in-memory render when the behavior calls for them. | Configuration and prompt helpers, transcript layout and search, and terminal style mapping. [Test registration](../../tests/CMakeLists.txt) |
| Protocol | Exchange in-memory JSON-RPC messages with the session and assert outbound messages, accepted updates, state changes, and response ordering. | Negotiation and fallback, replay commit and rollback, v1 prompt completion, v2 insertion and foreground state, cancellation, permissions, and elicitation. [Fixture](../../tests/acp_v1_fixture.hpp) · [ACP v1 turn tests](../../tests/acp_v1_turn_test.cpp) · [ACP v2 tests](../../tests/acp_v2_test.cpp) |
| Integration | Exercise the boundary between components, threads, child processes, or operating-system services. Use scripted children and inspect their results through the public interfaces. | Stdio framing and backpressure, final output before disconnect, protocol log permissions, shared routing and dedicated connection lifetime, prompt editor file handling, and executable build metadata. [Transport tests](../../tests/stdio_transport_test.cpp) · [Manager tests](../../tests/session_manager_test.cpp) · [Prompt editor tests](../../tests/prompt_editor_test.cpp) |
| PTY and end to end | Verify the built executable when behavior depends on terminal input bytes, rendered output, focus and input ownership, or foreground process and terminal state. | Running turn and overlay interaction, session switching, and external editor, pager, and authentication handoff. [Multi-session tests](../../tests/tui_multi_session_test.py) · [Job-control tests](../../tests/tui_job_control_test.py) · [External-terminal tests](../../tests/tui_external_terminal_test.py) · [URL review test](../../tests/tui_url_review_test.py) |

### Test authoring rules

- Identify the changed contract and existing coverage before adding a test.
  Add a regression only for behavior or a meaningful edge case the suite
  could otherwise miss. Update or parameterize an existing case when the
  contract and setup are shared; use a separate case for a distinct failure
  or transition when that makes diagnosis easier.
- Verify the contract at the lowest layer that can observe it. Use PTY
  coverage for actual input dispatch, visible interaction, view ownership,
  terminal I/O, and cross-layer behavior that lower layers cannot verify.
  Do not repeat protocol or manager assertions in a PTY scenario unless
  they establish a necessary end-to-end invariant.
- Assert observable outcomes and necessary ordering, identity, and isolation,
  not incidental implementation details. Do not pin wording, glyphs,
  spacing, or coordinates unless they are part of the contract. Use the
  screen tool for visual checks that do not need a persistent regression.
- Exercise shared UI behavior once rather than multiplying scenarios by ACP
  version, connection mode, or terminal size. Retain distinct wire behavior,
  negotiated capabilities, lifecycle guarantees, and platform-specific
  contracts at the appropriate layer.
- Remove assertions and cases made obsolete by an intentional specification
  change. Before removing redundant coverage, identify and verify the
  surviving regression check. Do not weaken coverage merely to pass CI.
- Keep scenarios focused. Reuse existing fixture helpers; extract a small
  testable component when a recurring contract warrants it, not a speculative
  abstraction or a production hook solely for tests.
- Keep every test safe to run alongside the others, as CI runs two at a time.
  Create files under a private temporary directory, never at a fixed path.
  CMake gives each PTY test its own `XDG_STATE_HOME` and PTY log directory;
  set `XDG_CONFIG_HOME` or `HOME` to a private directory when the scenario
  reads configuration. Reap every child the test starts. If tests must share
  a resource, serialize them with the CTest
  [`RESOURCE_LOCK`](https://cmake.org/cmake/help/latest/prop_test/RESOURCE_LOCK.html)
  property rather than relying on serial execution.

### Version and mode coverage in PTY scenarios

Shared UI flows run once, on one ACP version and connection mode, and the
lower layers cover what differs between them. The scenario names the reason
in a comment where the choice is not obvious.

| Scenario | Runs on | Lower-layer coverage of the variants it does not run |
| --- | --- | --- |
| `Mitten.MultiSession.Matrix.v1.per-session`, `Mitten.MultiSession.Matrix.v2.shared`, `Mitten.MultiSession.Matrix.v2.per-session` | A v1 permission answered across dedicated agent processes, and a v2 form whose draft survives switching, on a shared connection and on dedicated children. The v2 per-session run is the only check of startup replay on a dedicated v2 child and of form and idle updates attributed to the owning dedicated buffer. | The v1 shared run is omitted: `Mitten.MultiSession.SharedWorkflow` and `SessionManager.RoutesConcurrentTurnsAndRequestsOnOneConnection` cover v1 on a shared connection. |
| `Mitten.MultiSession.CatalogSearch` | v2: the delete capability reaches the switcher through v2 negotiation and saved sessions reopen with `session/resume`. | List paging, delete, and `session/load` in the `AcpV1` tests. |
| `Mitten.MultiSession.CombinedSwitcher` | v1: saved sessions reopen with `session/load`. | List paging and `session/resume` in the `AcpV2` tests. |
| `Mitten.PromptAttachmentShortcut` | v2. | The v1 image capability and prompt blocks in `AcpV1.SendsAttachmentsAsPromptContentBlocks`, and the v2 equivalents in `AcpV2.UsesV2ImageCapabilityObject`. |
| `Mitten.SessionKeybindings` | v1, which adds the busy and permission states. | Typed v2 option values in `AcpV2.ReadsInitialSettingsAndSendsTypedConfigValues` and `AcpV2PresetSettings.WaitsForIdleAndContinuesAfterAnAgentRejectsASetting`. |
| `Mitten.MultiSession.BackgroundNotices` | v1. | A v2 idle state completing a turn in `AcpV2.PublishesInterleavedMessageEventsAndSettlesTurn`, and a pending v2 form in `AcpV2.CancelsOnlyTheWithdrawnInteractionAndIgnoresRepeatedNotifications`. |

`Mitten.TranscriptDetails` checks that keys, commands, the mouse, and the
details picker reach the transcript, that the draft survives each view, and
that levels apply to the right buffer. The `Transcript` component tests
cover what each detail level renders. Each wait matches the whole intended
view, such as the draft without the picker, so a frame of the previous view
cannot satisfy it. A repeated notice proves nothing, so the clipboard checks
replace the notice before each copy and then wait for it.

Matrix and BackgroundNotices match each session's conversation view on one
screen. The session switcher also shows draft previews and statuses. Matrix
checks that neither session's transcript shows the other's output, and
BackgroundNotices reads its notices from the echo row of the active
conversation.

PermissionReview, SetupReview, and SessionSystemPrompts keep both versions
because their requests and option identifiers differ on the wire.
DedicatedLifecycle and SwitcherRestart keep their length. They are the only
checks of agent process lifetime across close, restart, and connection-mode
changes, and they already end their counts at causal endpoints.

### Asynchronous tests and failures

- Use bounded waits for explicit observable events or the intended complete
  screen state. Distinguish request receipt from completion; scope events
  by request, session, or connection identity and the relevant interval.
  Establish the starting state before triggering the action.
- Match the intended view as well as its marker. A label in a previous or
  different view, a redraw alone, or a global event count is not proof of
  completion. Assert on the same frame or event that satisfied the wait.
  Keep draining the PTY while waiting for agent side effects.
  [Screen and raw-byte assertions](#screen-and-raw-byte-assertions)
  describes the shared screen waits that return the matching snapshot.
- Prefer controlled fixture responses over fixed sleeps. On failure, report
  the wait condition, last observed state, relevant request history, and
  available process/log diagnostics.
  [Deterministic agent fixtures](#deterministic-agent-fixtures) describes
  request holds, checkpoints, and the failure summary for scripted agents.
- Investigate intermittent failures before changing assertions or timeouts.
  Distinguish a fixture/synchronization defect from an application regression.
  Use targeted repeated runs and platform comparisons to diagnose the cause,
  not retries, skipped tests, or relaxed assertions as a substitute for a fix.
  Increase a timeout only when evidence shows the condition is correct but
  the existing bound is insufficient.

PTY scenarios share process startup, output draining, bounded input,
resizing, waits, failure diagnostics, and cleanup through `PtyTerminal` in
`pty_support.py`. `pty_screen.py` decodes the visible terminal with pyte for
these tests and for the [TUI screen tool](tui-check.md). The scripted agents
share JSON-RPC message and session-update helpers in `acp_mock.py`. Keep
launch arguments, fixture setup, protocol sequences, and terminal assertions
with the scenarios they exercise.
[PTY support](../../tests/pty_support.py) ·
[Screen decoding](../../tests/pty_screen.py) ·
[Screen-layer tests](../../tests/pty_screen_test.py) ·
[ACP mock helpers](../../tests/acp_mock.py).

Assert visible text, the selected action, the destination of a reply, or
the resulting terminal state. Check raw output when bytes are the
interface, such as synchronization boundaries, cursor shape and
save/restore, alternate-screen transitions, and encoded keys. Check
`termios`, process groups, and reaping when they are the behavior under
test. Specify exact coordinates only when placement is the contract and
derive them from the viewport or captured screen where practical.

### Screen and raw-byte assertions

Use a screen wait when the assertion is about what the user sees, and in
particular when the same label can appear in more than one view. A byte
pattern can match a frame of the wrong view or a stale frame: the session
switcher's status column also shows `Disconnected`
([#109](https://github.com/hideoki/mitten/issues/109)). Use raw bytes when the
bytes are the contract, as listed above, and for job control and terminal
handoff.

Create the terminal with `screen=True`. The main calls are these:

| Call | Behavior |
| --- | --- |
| `wait_screen(predicate, description, after=None)` | Returns a coherent `Snapshot` of the current screen for which the predicate holds. A screen is coherent outside a synchronized update, so a partial frame never matches. With `after`, a snapshot or frame count, only a later complete redraw qualifies. |
| `wait_text(text, after=None)` | `wait_screen` for text on one row. |
| `wait_bytes(marker)` | Consumes and returns raw output through the NUL that ends the frame containing the marker. |
| `wait_for(check, description)` | Returns the first non-`None` result of a check that runs after each read, for conditions such as spinner updates. |
| `send(data, label=…)`, `key(*names)`, `resize(rows, columns)` | Bounded input, the [named keys](tui-check.md#run-an-interaction) of the screen tool, and a resize that waits for a redraw at the new size. |

Waits evaluate the screen as it stands after each read, not every frame.
A frame that a later frame in the same read replaces is not observed, and a
partial update at the end of a read hides a completed frame until the update
ends. Wait for states that persist until the test acts. When an intermediate
state matters, hold it in the fixture until the test has seen it.

A `Snapshot` is immutable. It provides `lines`, `text()`, `contains()`,
`highlighted()` for reverse-video text, `row_of()`, `region(rows, columns)`
with Python slices, `cursor`, and `ready()` for Mitten's idle prompt header.
Match a view and a region in one predicate, for example the conversation
status row together with the absence of the switcher title. `frame` counts
complete redraws and `update` also counts incremental updates such as the
spinner. A counter shows only that the terminal redrew. Assert the content
that the action produces.

Raw and screen waits share one position. A raw wait consumes output through
its frame, and a screen wait discards the bytes decoded into its snapshot.

Pass scenario setup that must succeed before the test receives the terminal,
such as creating the first session, as `startup`. When it fails, the terminal
cleans up the child and the reader before the exception propagates.

A failed wait raises `WaitFailed`. Its message lists the condition and
the timeout of that call, recent input, the process state and exit status, a reader error,
recent fixture events from the scenario's `context` callback, the last
visible screen with row numbers or, without a screen, the tail of the
unconsumed raw output, and the raw log path. `PtyTerminal` writes every byte to a raw log in `MITTEN_PTY_LOG_DIR`,
or the temporary directory when it is unset. `cleanup()` removes the log
after success and keeps it when an exception is propagating, so it outlives
the scenario's temporary directory. CTest sets the variable to
`build/tests/pty-logs/TEST_NAME`, which also receives the default raw log of
the nested screen tool runs in `Mitten.TuiCheck`. When a CI test step fails,
each job uploads that directory as the `pty-logs-debian` or `pty-logs-macos`
artifact, kept for seven days.

## Deterministic agent fixtures

Prefer the [protocol and integration tests](#test-responsibilities) for
request ordering, replies that arrive late, and connection lifetime. The
[protocol fixture](../../tests/acp_v1_fixture.hpp) delivers each message
explicitly, and the [manager tests](../../tests/session_manager_test.cpp)
script child processes without a terminal. Use a scripted agent in a PTY
scenario only when the outcome also depends on what the user sees or on
which view receives input.

[`acp_fixture.py`](../../tests/acp_fixture.py) provides the shared
mechanics for scripted agents whose scenarios need to control timing. An
agent records traffic and handles holds and deliveries through
`AgentFixture`. A scenario reads the event log and controls requests
through `Fixture`:

| Need | Use |
| --- | --- |
| Observe a request or a client response | `fixture.wait(since, method=..., session=..., params=..., pid=...)` returns the first matching event with its `pid` and `seq`. `params` matches exactly, `params_include` matches a subset, and `session` matches `params.sessionId`. |
| Scope an assertion to a causal interval | `start = fixture.mark()` before the action, then `fixture.wait(start, ...)`, `fixture.expect_none(start, ...)`, or `fixture.expect_count(n, start, ...)`. |
| Delay a specific request | `hold = fixture.hold(name, method, ...)` before the action. `hold.received()` waits until it claims a request, `hold.release()` lets the agent handle it normally, `hold.release(result=...)` or `hold.release(error=...)` answers it, and `hold.replied()` waits until the agent has sent the response. |
| Send an agent-initiated request or notification | `fixture.deliver(message, ..., pid=None)` sends the messages in order from one agent process, or from the process `pid`. |

Follow these rules when writing a scenario:

- Establish the starting state before you install a hold or take a
  checkpoint. Wait for the requests that earlier actions caused, because
  a hold claims the first matching request that arrives and a checkpoint
  counts every event recorded after it. Do not reset or filter a count to
  hide an unexpected request or child process.
- End an absence or count assertion at a causal endpoint.
  `expect_none` and `expect_count` query the log as it is when called and
  do not wait. Before calling them, reach a point that proves the events
  in question would already be recorded. For example, wait for a later
  screen that Mitten can draw only after it handles the earlier reply on
  the same connection, or wait until Mitten and every agent process have
  exited, as SwitcherRestart and DedicatedLifecycle do. A visible notice
  or a logged request does not rule out work that is still in flight. Do
  not substitute a quiet period.
- Match a hold by the parameters or session that distinguish the request.
  Each hold claims one request across all agent processes, so install a
  separate hold for each request that you control.
- Release dependent holds one at a time and wait for `hold.replied()`
  when the order of the responses matters. `received` marks arrival, and
  `replied` marks completion of the agent's response; neither proves that
  Mitten has processed the response, so follow it with a screen wait.
- Configure fixed agent behavior, such as capabilities or catalog
  contents, with flag files before Mitten starts. Do not toggle flags
  while a request may be in flight.
- Keep ACP v1 and v2 wire messages explicit in the agent. Holds and
  deliveries operate on JSON-RPC messages and do not translate between
  versions.

Failed waits and count assertions report the expected match and the most
recent fixture events, with the checkpoint marked. A failed screen wait in
the multi-session scenarios appends the same summary. The complete log
stays in `events.jsonl` in the scenario's temporary root while the
scenario runs.

The [multi-session agent](../../tests/multi_session_fixture.py) uses these
mechanics, and CatalogIsolation, SwitcherRestart, SetupReview,
PendingClose, RenameSessions, and the delayed load in SharedWorkflow show
holds and checkpoints in use. Self-contained agents that answer each
request in order, such as the [screen tool agent](../../tools/tui_check_agent.py)
and the agents in the keybinding scenarios, do not need them.

## Local verification

Test layout at supported terminal sizes only (80 × 24 and larger; see the
[supported terminal size](specification.md#supported-terminal-size)). Use a
normal working size for ordinary UI checks and the minimum size where the
change depends on it. Cover resizing with one representative case. Do not add
a size matrix or tests for unsupported dimensions. Keep safety checks, such as
request identity and authorization guards, in tests that do not assert
unsupported layouts.

Reuse a build directory configured for this checkout. Build the affected
target and select the smallest test set that observes the changed behavior.

| Change | Local checks |
| --- | --- |
| Terminal layout, colors, focus, or modal navigation | Use the [TUI screen tool](tui-check.md) with the relevant scenario. Add a focused PTY test when the behavior depends on terminal input, drawing, or process handoff. |
| Text formatting or transcript grouping observable without a terminal | Run the component tests for the relevant renderer, style, or editor. |
| ACP messages, state, or request handling | Run the relevant protocol and session tests. Use PTY tests when the change also affects input routing or what the user can see. |
| Shared infrastructure or platform-sensitive changes | Run the affected layers and relevant PTY scenarios on the affected hosts. Expand to the full suite when risk warrants it. |

`tools/verify.sh` passes trailing arguments to CMake or CTest, prints a
one-line result with the log path, and returns the wrapped command's exit
status. The complete log stays at that path for inspection.

```sh
tools/verify.sh build build --target mitten
tools/verify.sh test build -R '^Mitten\.MultiSession\.PermissionReview\.v2$'
```

Build the corresponding test targets before running component or protocol
tests. See the [CI matrix](#current-ci) for test coverage by platform and trigger.

## Verification commands

Run from the repository root with Python 3, Git, and normal build tools
available. Use a host with working PTYs and access to the controlling
terminal for the job-control scenarios.

```sh
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --show-only=json-v1

ctest --test-dir build --output-on-failure --no-tests=error -R '^(AcpV[12]|SessionManager\.|Mitten\.MultiSession\.)'
ctest --test-dir build --output-on-failure --no-tests=error -R '^Mitten\.(AgentJobControl|ExternalTerminal)\.'
ctest --test-dir build --output-on-failure --no-tests=error --parallel 1
```

## Not implemented

These records are not current policy. Do not rely on their labels,
selections, or measurements when running or changing CI.

- [Test consolidation and CI proposals](../archive/test-ci-proposals.md):
  CTest labels, a reduced CI matrix, the audit of duplicated PTY coverage
  with the regressions to preserve, and follow-up ideas from
  [#44](https://github.com/hideoki/mitten/issues/44).
- [CI performance record](../benchmarks/ci-performance.md): runner timings
  for serial and parallel CTest at specific revisions.
