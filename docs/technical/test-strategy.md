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
| Debian 13 | `ubuntu-24.04` with a `debian:13-slim` container | Installs CMake, g++, Git, Ninja, and Python 3. |
| macOS 26 | `macos-26` | Builds with `/usr/bin/clang++`. |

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

Before accepting a full run, confirm that CMake found Python 3 and Git and
that CTest lists the expected PTY cases. The configure step prints
`Mitten PTY tests: N (Python3 …, Git found: …)`, and
`ctest --test-dir build -N -L pty` lists the registered cases. Without Python 3,
CMake warns and registers no PTY tests. CTest registers the optional
`Mitten.TuiCheck` case only when the configured Python interpreter can
import `pyte`. The CI jobs do not install `pyte`, so they skip that case. See the [TUI screen tool guide](tui-check.md) for setup and the
focused CTest command.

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
| `unit` | GoogleTest cases outside the protocol and integration suites, including the TUI component tests. |
| `protocol` | `JsonRpc.*` and suites beginning with `AcpV1` or `AcpV2`. |
| `integration` | `SessionManager.*`, `StdioTransport.*`, `ProtocolLog.*`, `PromptArchiveTest.*`, `PromptEditor.*`, and `Mitten.BuildInfo`. |
| `pty` | The Python PTY registrations, including `Mitten.TuiCheck` when `pyte` is available. |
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

### Asynchronous tests and failures

- Use bounded waits for explicit observable events or the intended complete
  screen state. Distinguish request receipt from completion; scope events
  by request, session, or connection identity and the relevant interval.
  Establish the starting state before triggering the action.
- Match the intended view as well as its marker. A label in a previous or
  different view, a redraw alone, or a global event count is not proof of
  completion. Assert on the same frame or event that satisfied the wait.
  Keep draining the PTY while waiting for agent side effects.
- Prefer controlled fixture responses over fixed sleeps. On failure, report
  the wait condition, last observed state, relevant request history, and
  available process/log diagnostics.
- Investigate intermittent failures before changing assertions or timeouts.
  Distinguish a fixture/synchronization defect from an application regression.
  Use targeted repeated runs and platform comparisons to diagnose the cause,
  not retries, skipped tests, or relaxed assertions as a substitute for a fix.
  Increase a timeout only when evidence shows the condition is correct but
  the existing bound is insufficient.

PTY scenarios share process startup, resizing, frame collection, and
bounded waits through `pty_support.py`. The scripted agents share JSON-RPC
message and session-update helpers in `acp_mock.py`. Keep protocol sequences
and terminal assertions with the scenarios they exercise.
[PTY support](../../tests/pty_support.py) ·
[ACP mock helpers](../../tests/acp_mock.py).

Assert visible text, the selected action, the destination of a reply, or
the resulting terminal state. Check raw output when bytes are the
interface, such as synchronization boundaries, cursor shape and
save/restore, alternate-screen transitions, and encoded keys. Check
`termios`, process groups, and reaping when they are the behavior under
test. Specify exact coordinates only when placement is the contract and
derive them from the viewport or captured screen where practical.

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
