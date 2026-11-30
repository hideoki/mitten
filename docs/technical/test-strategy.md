# Test strategy and CI execution policy

[Issue #44](https://github.com/hideoki/mitten/issues/44) proposes the
test layers, CI selections, and consolidation work described here. The
[current workflow](../../.github/workflows/tests.yml) builds and runs the full
suite serially on Debian 13 and macOS 26 for pull requests, pushes to `main`,
and manual dispatches. The proposed selections require CTest labels and
workflow changes after review.

## Test responsibilities

| Layer | Responsibility | Current examples |
| --- | --- | --- |
| Unit and component | Exercise a focused interface with controlled inputs. Use temporary files or an in-memory render when the behavior calls for them. | Configuration and prompt helpers, transcript layout and search, and terminal style mapping. [Test registration](../../tests/CMakeLists.txt) |
| Protocol | Exchange in-memory JSON-RPC messages with the session and assert outbound messages, accepted updates, state changes, and response ordering. | Negotiation and fallback, replay commit and rollback, v1 prompt completion, v2 insertion and foreground state, cancellation, permissions, and elicitation. [Fixture](../../tests/acp_v1_fixture.hpp) · [ACP v1 turn tests](../../tests/acp_v1_turn_test.cpp) · [ACP v2 tests](../../tests/acp_v2_test.cpp) |
| Integration | Exercise the boundary between components, threads, child processes, or operating-system services. Use scripted children and inspect their results through the public interfaces. | Stdio framing and backpressure, final output before disconnect, protocol log permissions, shared routing and dedicated connection lifetime, prompt editor file handling, and executable build metadata. [Transport tests](../../tests/stdio_transport_test.cpp) · [Manager tests](../../tests/session_manager_test.cpp) · [Prompt editor tests](../../tests/prompt_editor_test.cpp) |
| PTY and end to end | Verify the built executable when behavior depends on terminal input bytes, rendered output, focus and input ownership, or foreground process and terminal state. | Running turn and overlay interaction, session switching, and external editor, pager, and authentication handoff. [Multi-session tests](../../tests/tui_multi_session_test.py) · [Job-control tests](../../tests/tui_job_control_test.py) · [External-terminal tests](../../tests/tui_external_terminal_test.py) |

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
tests. CI runs routine full regressions on both supported platforms.

## Audit findings

| Current coverage | Proposed consolidation and coverage to preserve |
| --- | --- |
| `Mitten.Spinner.{braille,line,circle,Monochrome}` repeats the same prompt, resize, picker, multiline, prefix-overlay, and cancel sequence. `check_prompt_frame` also requires one exact sequence of style escapes and literals for every full frame. [Spinner tests](../../tests/tui_spinner_test.py) | Run the lifecycle once in color with braille, including the case's unique per-session timing checks. Give named-preset launch, line and circle glyph selection, and monochrome output shorter checks. Keep one precise check for synchronized updates, steady cursor and its restored position after resize, animation while a prefix overlay is visible, and idle restoration. Check effective style for bold and color where the order of equivalent SGR codes has no bearing on the result. Keep configuration parsing for all three spinner names in `AgentConfig`. |
| All four `Mitten.MultiSession.Matrix` combinations repeat two concurrent turns, attachments, switching, and the narrow picker animation including the prefix overlay. `SharedWorkflow` and `DedicatedLifecycle` also open and switch buffers. [Multi-session tests](../../tests/tui_multi_session_test.py) | A representative shared run can own picker resize and animation. Keep v1 permission (including the replaced-question key guard in `SharedWorkflow`), v2 form and replay, dedicated child lifetime and rejected opens, and isolation during restart while another session is running. Prove concurrent routing on a shared child and isolation across dedicated children at integration level before shortening the four combinations. Keep targeted PTY assertions for the v2 form draft across a switch and for the view preserving focus and content after background work. |
| `CatalogSearch.v1/v2`, `CombinedSwitcher.v1/v2`, and `WelcomeViews.v1/v2` repeat picker interactions. Catalog search also asserts which reopen request the chosen row triggers. [Multi-session tests](../../tests/tui_multi_session_test.py) | Share one full navigation, filtering, and draft-preservation exercise. Keep short cases where the selected row must lead to v1 load or v2 resume/replay, and where negotiated capabilities change which view or actions are available. Preserve request-scoped catalog questions, stale replies, and a turn form that remains active after a catalog interaction. |
| `PromptAttachmentShortcut.v1/v2` exercises the same completion and editing keys. `SessionKeybindings.v1/v2` repeats the same settings-menu navigation and preserves an extra v1 busy/permission/cancel branch. [Keybinding tests](../../tests/tui_keybindings_test.py) | Exercise the full editing and navigation flows once. Keep the v1 busy branch and check both wire paths for typed settings, resource links, and image capability and payloads. Leave a shorter PTY check where a changed protocol reply can affect the settings UI. |
| `TranscriptDetails` repeats content checks covered by the transcript component tests while exercising real key dispatch, click mapping, window ownership, and clipboard invocation. [PTY test](../../tests/tui_details_test.py) · [Component tests](../../tests/tui_transcript_test.cpp) | Assert formatting, grouping, labels, and detailed search results at component level. Keep PTY coverage for keyboard and mouse dispatch, equivalent Shift-Tab encodings, draft and view state across switches, and copying the selected content. |

The protocol and manager fixtures already cover late cancellation completion,
uncertain delivery and explicit retry, successful and rejected replay,
disconnect after final frames, and routing of replies and agent questions
while another session is active. Carry these cases forward when moving
checks out of PTY tests. Keep real process and terminal coverage for
background launch rejection, stopped child and descendant cleanup,
terminal sign-in, and editor/pager handoff across completion, failure,
and interrupt. The macOS-specific protocol log ACL case must run on macOS.
[Manager tests](../../tests/session_manager_test.cpp) ·
[Protocol log tests](../../tests/stdio_transport_test.cpp)

## Proposed CTest labels

Give every test one layer label, with additional labels for CI selections.

| Label | Initial assignment |
| --- | --- |
| `unit` | GoogleTest cases outside the protocol and integration families below, including `Transcript.*` and `TuiStyle.*`. |
| `protocol` | `JsonRpc.*` and all suites beginning with `AcpV1` or `AcpV2`. |
| `integration` | `SessionManager.*`, `StdioTransport.*`, `ProtocolLog.*`, `PromptArchiveTest.*`, `PromptEditor.*`, and `Mitten.BuildInfo`. |
| `pty` | The Python PTY registrations. |
| `core` | All `unit`, `protocol`, and `integration` tests, including the cases conditional on the host OS. |
| `smoke` | Five PTY tests covering launch and input, v2 replay and form elicitation, dedicated-child lifecycle, job control, and screen handoff. The initial set is `Mitten.PromptKeybindings`, `Mitten.MultiSession.DedicatedLifecycle`, `Mitten.MultiSession.Matrix.v2.shared`, `Mitten.AgentJobControl.restart`, and `Mitten.ExternalTerminal.editor-screen`. |
| `platform-sensitive` | All `Mitten.AgentJobControl.*` and `Mitten.ExternalTerminal.*` cases, `Mitten.Spinner.braille` and `Mitten.Spinner.Monochrome`, `Mitten.MultiSession.Matrix.v2.shared`, `Mitten.PromptKeybindings`, `Mitten.TextInputKeybindings`, `Mitten.PrefixKeyHints`, and `Mitten.TranscriptDetails`. |

GoogleTest discovery can attach labels with `PROPERTIES LABELS` and
disjoint `TEST_FILTER` patterns for suites that share an executable. Set
properties on the explicit `add_test` entries for the CLI and PTY tests.
Compare the before and after inventories with `ctest --show-only=json-v1`
on both platforms and verify that every case is still discovered once
with the intended labels. Python 3 enables the PTY registrations and Git
enables `Mitten.WorkspaceFileSearch`. Check both tools and the expected PTY
inventory before accepting a full run, since finding some tests does not
prove those cases were registered. [CTest inventory](https://cmake.org/cmake/help/v3.31/manual/ctest.1.html#show-as-json-object-model) ·
[GoogleTest discovery](https://cmake.org/cmake/help/v3.31/module/GoogleTest.html#gtest-discover-tests)

## Proposed CI matrix

| When | Debian 13 | macOS 26 |
| --- | --- | --- |
| Local iteration | Build and run affected layers on the host. Use a PTY for terminal changes. | Same. Run the platform-sensitive set here for changes that affect macOS behavior. |
| Code pull request | Build, `core` and `smoke`. | Run a full manual check on the candidate revision before merging changes to terminal I/O, key decoding, process or filesystem handling, build and toolchain configuration, or macOS-specific code. |
| Code update to `main` | Build and full suite. | Build, `core` and `platform-sensitive`. |
| Release candidate or manual verification | Build and full suite at the selected revision. | Build and full suite at the same revision. |

Use the full manual matrix before merging changes that affect test discovery,
PTY fixtures, or CI selection. Also run the affected cases before merging a
change whose regression case is outside the default PR selection. This
keeps pre-merge feedback for the touched behavior.

Use the manual workflow dispatch on the candidate branch or tag and verify
the run's commit SHA. If the candidate revision is unavailable to the
workflow, reproduce the full suite for that revision on both supported
platforms.

### Verification commands

Run from the repository root with Python 3, Git, and normal build tools
available. Use a host with working PTYs and access to the controlling
terminal for the job-control scenarios.

```sh
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --show-only=json-v1

# Focused verification with today's test names.
ctest --test-dir build --output-on-failure --no-tests=error -R '^(AcpV[12]|SessionManager\.|Mitten\.MultiSession\.)'
ctest --test-dir build --output-on-failure --no-tests=error -R '^Mitten\.(AgentJobControl|ExternalTerminal)\.'

# Full serial verification on each platform, before and after labeling.
ctest --test-dir build --output-on-failure --no-tests=error --parallel 1
```

After label registration, use one label expression for a union of sets.

```sh
ctest --test-dir build --output-on-failure --no-tests=error -L '^protocol$'
ctest --test-dir build --output-on-failure --no-tests=error -L '^(core|smoke)$'
ctest --test-dir build --output-on-failure --no-tests=error -L '^(core|platform-sensitive)$'
```

## Baseline and projected cost

The [serial GitHub Actions run for `02a179b`](https://github.com/hideoki/mitten/actions/runs/46082482423)
provides the comparison below. Configure, build, and job duration come from
step or job timestamps, and CTest durations come from the test logs.

| Runner | Configure | Build | CTest wall time | PTY cases and summed duration | Full job |
| --- | ---: | ---: | ---: | ---: | ---: |
| Debian 13 | 9 s | 256 s | 98.58 s (316 cases) | 49 (85.64 s) | 390 s |
| macOS 26 | 13 s | 63 s | 167.44 s (317 cases) | 49 (140.81 s) | 248 s |

The extra macOS case checks extended ACLs on an owner-only protocol log.
The four spinner tests took 11.26 s on Debian and 18.77 s on macOS.
The four shared/dedicated protocol matrix cases took 12.24 s and 18.71 s.
Those are the total costs of the candidate groups. Any retained scenarios
and replacement checks still contribute to the total.

| Proposed selection | Estimate from the serial baseline | Coverage trade-off |
| --- | --- | --- |
| Debian PR, `core` alone | 267 cases, about 13 s in CTest. | Wire and subprocess coverage, with no built-executable terminal interaction. |
| Debian PR, `core` + `smoke` | 272 cases, about 23 s in CTest and about 314 s for the job. | About 10 s over core alone buys five terminal scenarios. Compared with both full PR jobs, a routine PR saves about 5.4 runner-minutes before manual checks. |
| macOS `main`, `core` + `platform-sensitive` | 285 cases, about 75 s in CTest and 155 s for the job. | Saves about 1.5 runner-minutes on each code update. Thirty-two PTY cases move to full macOS verification. Debian still runs all 49. |
| Full manual or release | Same selections and baseline job durations as today. | Both platforms exercise every applicable regression at the candidate revision. |

The estimates subtract the summed durations of omitted cases and keep the
other job steps fixed. They model runner time for one reference run.
Debian build time still dominates PR feedback, and the macOS reduction on
`main` saves runner time while the Debian full job remains the longer job.

The [serial run for `5bb222a`](https://github.com/hideoki/mitten/actions/runs/46119906878)
passed 318 cases in 94.98 s on Debian and 319 cases in 186.56 s on macOS.
The respective build steps took 180 s and 63 s. The two runs show how
much build and test duration can vary.

### Local parallelism check

On macOS 15.7.3 (arm64, Apple Clang 17, CMake 4.5), both full runs for
`5bb222a` passed all 319 tests. CTest took 120.16 s at `--parallel 1` and
57.64 s at `--parallel 2` in one run per setting. Use the CI pilot below to
measure repeatability and wall time on the Debian 13 and macOS 26 runners.

## Follow-up work

1. Review the label inventory and matrix, then register labels separately
   from any consolidation. For each proposed consolidation above, identify
   the regression and the case that will still catch it, verify that case,
   and then shorten the expensive scenario.
2. Benchmark serial CTest against `--parallel 2` on both CI runners using
   the same revision, build settings, and test inventory. Repeat each mode
   at least three times and record configure, build, CTest and job wall
   time, plus failures and timeouts. Audit private temporary directories,
   per-test state, child cleanup, and PTY waits first. Use a CTest
   resource lock for any proven shared resource, and retain serial
   execution for groups that become unreliable under load.
   [CTest resource locks](https://cmake.org/cmake/help/v3.31/prop_test/RESOURCE_LOCK.html)
3. Enable cancellation for superseded runs within the same PR once the
   workflow is updated. Scope concurrency to the workflow and PR number
   so parallel PRs and manual or release verification remain independent.
   Compare time consumed by canceled runs and time to the latest PR result.
   [GitHub Actions concurrency](https://docs.github.com/en/actions/reference/workflows-and-actions/workflow-syntax#concurrency)
4. Evaluate an allowlist for documentation-only changes, initially Markdown
   under `docs/`, `README.md`, and `AGENTS.md`. Keep a stable required
   check that reports a successful documentation-only decision while the
   build and test jobs are skipped. Workflow-level path filtering can leave
   a required check pending. Run normal code CI for mixed changes or
   an unavailable or incomplete diff, and always run the full matrix for
   manual and release verification. Verify the repository's required checks
   with docs-only, mixed, and workflow changes before rolling this out.
   [GitHub Actions path filtering](https://docs.github.com/en/actions/reference/workflows-and-actions/workflow-syntax#onpushpull_requestpull_request_targetpathspaths-ignore)
