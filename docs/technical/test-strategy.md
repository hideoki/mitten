# Test strategy and CI execution policy

This reference describes the implemented test layers, local verification,
and CI execution. Proposed changes and historical measurements live in
separate records, listed under [Not implemented](#not-implemented).

## Current CI

The [Tests workflow](../../.github/workflows/tests.yml) runs on pushes to
`main`, pull requests, and manual dispatches. Each of its two jobs
configures with CMake and Ninja and builds with `--parallel 2`. It runs
the registered tests serially with `ctest --output-on-failure --no-tests=error`,
selecting them by [label](#ctest-labels) as follows.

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
`Mitten.MultiSession.DedicatedLifecycle`, and
`Mitten.MultiSession.SwitcherRestart`. CMake registers them only when the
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
| `unit` | GoogleTest cases outside the protocol and integration suites, including the TUI component tests, and `TestSupport.PtyScreen`, which checks the shared screen layer against a scripted PTY child. |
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

Add a regression when a bug or behavior change exposes a contract that the
suite could otherwise miss. Reproduce the failure at the lowest layer that
can observe it and assert the final outcome and any ordering or isolation
that matters. Extend an existing case or parameterize it when the setup and
contract are shared. Give a distinct transition or failure path its own
case when that makes the failure easier to diagnose. Add a PTY scenario
when a lower layer cannot observe the failure, such as a key reaching the
wrong dialog, an incorrect owning buffer after an asynchronous update, or
a handoff that fails to restore the terminal. Use bounded waits for fixture
events and complete frames, and keep draining the PTY while waiting for an
agent side effect.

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
  and a local parallelism check at specific revisions.
