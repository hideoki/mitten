# Test consolidation and CI proposals

**Historical and non-authoritative.** These proposals come from
[#44](https://github.com/hideoki/mitten/issues/44) and were never
implemented as proposed. The CTest labels were registered later (see the
[test strategy](../technical/test-strategy.md#ctest-labels)), but the
workflow still runs the full suite serially. For current policy, see the
[test strategy](../technical/test-strategy.md). Measurements behind the cost
estimates are in the [CI performance record](../benchmarks/ci-performance.md).
Track any work you pursue in a [GitHub issue](https://github.com/hideoki/mitten/issues)
instead of extending this record.

## Audit findings at #44

The audit describes the test suite at [`61ee403`](https://github.com/hideoki/mitten/commit/61ee4030639df0abbfd56601a4814bae195efd98).

| Coverage at the time of the audit | Proposed consolidation and coverage to preserve |
| --- | --- |
| `Mitten.Spinner.{braille,line,circle,Monochrome}` repeats the same prompt, resize, picker, multiline, prefix-overlay, and cancel sequence. `check_prompt_frame` also requires one exact sequence of style escapes and literals for every full frame. [Spinner tests][audit-spinner] | Run the lifecycle once in color with braille, including the case's unique per-session timing checks. Give named-preset launch, line and circle glyph selection, and monochrome output shorter checks. Keep one precise check for synchronized updates, steady cursor and its restored position after resize, animation while a prefix overlay is visible, and idle restoration. Check effective style for bold and color where the order of equivalent SGR codes has no bearing on the result. Keep configuration parsing for all three spinner names in `AgentConfig`. |
| All four `Mitten.MultiSession.Matrix` combinations repeat two concurrent turns, attachments, switching, and the narrow picker animation including the prefix overlay. `SharedWorkflow` and `DedicatedLifecycle` also open and switch buffers. [Multi-session tests][audit-multi-session] | A representative shared run can own picker resize and animation. Keep v1 permission (including the replaced-question key guard in `SharedWorkflow`), v2 form and replay, dedicated child lifetime and rejected opens, and isolation during restart while another session is running. Prove concurrent routing on a shared child and isolation across dedicated children at integration level before shortening the four combinations. Keep targeted PTY assertions for the v2 form draft across a switch and for the view preserving focus and content after background work. |
| `CatalogSearch.v1/v2`, `CombinedSwitcher.v1/v2`, and `WelcomeViews.v1/v2` repeat picker interactions. Catalog search also asserts which reopen request the chosen row triggers. [Multi-session tests][audit-multi-session] | Share one full navigation, filtering, and draft-preservation exercise. Keep short cases where the selected row must lead to v1 load or v2 resume/replay, and where negotiated capabilities change which view or actions are available. Preserve request-scoped catalog questions, stale replies, and a turn form that remains active after a catalog interaction. |
| `PromptAttachmentShortcut.v1/v2` exercises the same completion and editing keys. `SessionKeybindings.v1/v2` repeats the same settings-menu navigation and preserves an extra v1 busy/permission/cancel branch. [Keybinding tests][audit-keybindings] | Exercise the full editing and navigation flows once. Keep the v1 busy branch and check both wire paths for typed settings, resource links, and image capability and payloads. Leave a shorter PTY check where a changed protocol reply can affect the settings UI. |
| `TranscriptDetails` repeats content checks covered by the transcript component tests while exercising real key dispatch, click mapping, window ownership, and clipboard invocation. [PTY test][audit-details] · [Component tests][audit-transcript] | Assert formatting, grouping, labels, and detailed search results at component level. Keep PTY coverage for keyboard and mouse dispatch, equivalent Shift-Tab encodings, draft and view state across switches, and copying the selected content. |

The protocol and manager fixtures already cover late cancellation completion,
uncertain delivery and explicit retry, successful and rejected replay,
disconnect after final frames, and routing of replies and agent questions
while another session is active. Carry these cases forward when moving
checks out of PTY tests. Keep real process and terminal coverage for
background launch rejection, stopped child and descendant cleanup,
terminal sign-in, and editor/pager handoff across completion, failure,
and interrupt. The macOS-specific protocol log ACL case must run on macOS.
[Manager tests][audit-manager] ·
[Protocol log tests][audit-protocol-log]

[audit-spinner]: https://github.com/hideoki/mitten/blob/61ee4030639df0abbfd56601a4814bae195efd98/tests/tui_spinner_test.py
[audit-multi-session]: https://github.com/hideoki/mitten/blob/61ee4030639df0abbfd56601a4814bae195efd98/tests/tui_multi_session_test.py
[audit-keybindings]: https://github.com/hideoki/mitten/blob/61ee4030639df0abbfd56601a4814bae195efd98/tests/tui_keybindings_test.py
[audit-details]: https://github.com/hideoki/mitten/blob/61ee4030639df0abbfd56601a4814bae195efd98/tests/tui_details_test.py
[audit-transcript]: https://github.com/hideoki/mitten/blob/61ee4030639df0abbfd56601a4814bae195efd98/tests/tui_transcript_test.cpp
[audit-manager]: https://github.com/hideoki/mitten/blob/61ee4030639df0abbfd56601a4814bae195efd98/tests/session_manager_test.cpp
[audit-protocol-log]: https://github.com/hideoki/mitten/blob/61ee4030639df0abbfd56601a4814bae195efd98/tests/stdio_transport_test.cpp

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
