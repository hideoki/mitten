# Multi-session review history

**Historical and non-authoritative.** For the current design, see
[Session lifecycle and routing](../technical/session-lifecycle.md).

The implementation review found 14 issues between the first multi-session
matrix run at `d14a5b8` and the final follow-up at `f69e62f`. Each finding
below records the behavior verified by its regression case.

The original review keeps the full reproductions, severity ratings, and
acceptance criteria. The phase plan and ACP v2 notes also remain in Git
history.

```sh
git show 4cbc1b2:docs/multi-session-implementation-issues.md
git show d14a5b8:docs/multi-session-design.md
git show edbbe184:docs/acp-v2.md
```

## Findings and regression coverage

### Opening, replay, and recovery

| Issue | Verified behavior | Regression |
| --- | --- | --- |
| 1. Close during required authentication blocked later opens | Closing the auth-required buffer releases the shared opening slot, including when another open is queued. | `ClosingAnAuthenticationRequiredOpenReleasesTheSharedHandshake` |
| 2. Duplicate loads launched two dedicated children | A saved identity is reserved through initialization, sign-in, and replay. Duplicate loads share the handle, and a failed attempt releases the reservation. | `ReservesDedicatedLoadsThroughInitializationAuthenticationAndReplay` |
| 3. Queued buffers stayed in Starting after failed initialization | The failed child settles all queued opens. A later open can start a new child. | `FailedInitializationFailsQueuedOpensAndAllowsAnotherChild` |
| 6. Restart failed on the empty welcome screen | Both restart forms start a session in the startup directory with the reloaded connection mode. | `Mitten.MultiSession.WelcomeRestart` |
| 7. Close left an erased handle in the reopen queue | Closing a queued manual reopen removes its reservation and allows later opens to proceed. | `ClosingAQueuedManualReopenCancelsItsReservation` |
| 9. Replay overflow on manual reopen stalled the shared queue | The failed replay keeps the old transcript, consumes the late response, and lets later opens finish. | `SettlesLaterOpensAfterAManualReopenExceedsTheReplayLimit` |
| 10. Restart used another buffer's saved ID | The failed startup load and failed new session each retry their own operation in their own directory. | `Mitten.MultiSession.RestartSavedTarget` |
| 11. Restart bypassed the saved identity reservation | Restart rejects a saved session that is already attached or reserved in another generation. | `RejectsRestartWhileAnotherGenerationOwnsTheSavedSession` |

### Catalog, close, and interactions

| Issue | Verified behavior | Regression |
| --- | --- | --- |
| 4. Pending catalog query blocked prompt submission | The user can leave the picker and submit immediately. Late pages from dismissed or replaced queries are ignored. | `Mitten.MultiSession.CatalogIsolation` |
| 5. Temporary catalog sign-in and questions were unreachable | The picker exposes the temporary child's ACP v1 sign-in, request-scoped form, and URL review. Dismissing it reaps the child. | `Mitten.MultiSession.CatalogInteractions` |
| 8. Typing during remote close could lose a draft | A pending close locks only the target draft. A rejected close restores editing. | `Mitten.MultiSession.PendingClose` |
| 12. Turn question hid a catalog question on the same child | Both interactions remain independently answerable, with the correct RPC IDs and retained form input. | `Mitten.MultiSession.CatalogDuringTurnForm` |
| 13. Permission remained actionable after a manual reopen failed | Replay overflow cancels the request, invalidates the old choice, and keeps the buffer closable while the delayed load reply settles. | `SettlesLaterOpensAfterAManualReopenExceedsTheReplayLimit` |
| 14. Permission remained actionable after startup load rejection | The rejected load cancels its permission once. The old choice is invalid, and another session can open on the same child. | `CancelsPermissionAfterRejectedStartupLoadAndReusesTheConnection`, `Mitten.MultiSession.CloseRejectedStartupLoad` |

Unqualified test names are in the [session manager suite](../../tests/session_manager_test.cpp).
`Mitten.MultiSession.*` entries are [CTest PTY cases](../../tests/CMakeLists.txt)
using [mock agents](../../tests/tui_multi_session_test.py).

## Historical verification

These macOS counts describe the revision under review.

| Revision | Passing CTest cases | Review result |
| --- | ---: | --- |
| `d14a5b8` | 221 | The ACP v1 and v2 PTY matrix passed in both connection modes. Additional review found issues 1–8. |
| `cffa33e` | 230 | Regressions for issues 1–8 passed. Additional mock runs found issues 9–12. |
| `ee1e51f` | 234 | Regressions for issues 9–12 passed. An additional manager test found issue 13. |
| `7b7b217` | 235 | Regression for issue 13 passed, including cleanup on a failed cancellation write. A startup-load fixture exposed issue 14. |
| `f69e62f` | 238 | Startup-load permission cleanup passed on rejected, authentication-required, and malformed responses. |

The historical implementation smoke run used `codex-acp` 2.8.0 in shared
mode. With ACP v1 and v2 it opened two directories, held two submissions
outstanding, and settled both without a protocol error. That run observed
ACP submission and completion order. The test matrix and review cases
above used mocks.

Earlier ACP v2 smoke checks with the same adapter exercised replay after
restart, session settings, context usage, command discovery, attachments,
and foreground cancellation. The original v2 notes retain the details.
