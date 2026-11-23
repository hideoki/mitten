# Multi-session implementation issues

Reviewed the implementation at `d14a5b8` from design baseline `dd30ba0`, against the seven phases in [the design](multi-session-design.md). The existing macOS build was rebuilt at `d14a5b8`. All 221 CTest cases passed, including the four ACP version/connection mode PTY workflows. The review used local mock agents. The real-agent results in the design note are from the implementation run.

## 1. Closing an authentication-required open stalls the shared connection (high)

**Evidence.** An additional ACP v1 mock returned authentication-required for the initial new session. Closing that buffer succeeded. The next open remained at `Initializing ACP v1` with an empty ID. The failed RPC has already returned, but `route_response` retains the opening handle during authentication. `remove_buffer` erases the buffer without clearing that reservation. No later response will release it. See [response routing](../src/session_manager.cpp) and [buffer removal](../src/session_manager_lifecycle.cpp).

**Acceptance.** Close the authentication-required buffer both before and after queuing another open. The next request reaches the child and settles. Preserve late-response isolation when abandoning a handshake whose RPC really is outstanding. Cover closing the last buffer and opening again from the welcome screen.

## 2. Duplicate loads can attach two dedicated children to the same conversation (high)

**Evidence.** An additional mock delayed initialization of a dedicated child. Two consecutive manager loads of the same preset, directory and saved ID returned handles 2 and 3. Both reached remote ID `b`. The duplicate check consults `attached_id()`, `opening_id()` and the queue. A newly allocated child stores its target in `prepare_reopen`, but `opening_id()` exposes it only after initialization, in `LoadingSession`. Both children can subsequently modify the same conversation. See [open reservation](../src/session_manager.cpp) and [session identity](../src/acp_v1.cpp).

**Acceptance.** Reserve the saved identity before starting the child and retain it through initialization, authentication and replay. Duplicate loads throughout that interval return the same local handle, launch one child and send one load. Release the reservation on failure so an explicit retry can succeed.

## 3. Queued shared opens survive failed initialization in a permanently starting state (high)

**Evidence.** By code inspection, `find_shared_connection` admits callers as soon as the transport is active. If another open queues while initialization is pending and initialization then fails, `route_response` calls `retire_connection` and returns. Retirement removes the generation from the manager without failing or publishing the queued buffers. Their snapshots still say Starting, and their pending-work state prevents close. See [initialization failure and queued opens](../src/session_manager.cpp).

**Acceptance.** Hold initialize, queue a second open, then return an unsupported version or invalid result while keeping the mock alive. Both handles must reach a terminal, closable state with a diagnostic. A subsequent open must use a fresh child.

## 4. Browsing saved history changes the conversation's prompt availability (medium)

**Evidence.** In a manager probe an idle session immediately changed to `Listing sessions` with `can_submit=false` while a list response was withheld. Dismissing the picker leaves the same shared request pending. A slow catalog therefore prevents submitting a turn from that buffer even after returning to it. A second picker also cannot issue a fresh query until the old one returns. See [catalog request state](../src/acp_v1.cpp) and [picker dispatch](../src/tui_sessions.cpp).

**Acceptance.** Track list activity by catalog query, filter and cursor independently of foreground state. Close the picker before the mock replies, immediately submit a prompt and reopen the catalog with a different filter. Verify that the prompt proceeds and the old page cannot populate the new picker.

## 5. Questions and sign-in on a temporary catalog connection are unreachable (medium)

**Evidence.** By code inspection, the catalog command creates a catalog-only buffer when no live buffer is available. The TUI excludes that handle from its views. The browser reads catalog pages and errors, but has no controls for that handle's request-scoped form, URL review or authentication. During the list RPC the browser waits for a response while the agent may be waiting for the user. Dismissing it tears down the child. See [catalog lifetime](../src/session_manager_lifecycle.cpp), [publication and picker handling](../src/tui_sessions.cpp) and [catalog input](../src/tui_input.cpp).

**Acceptance.** Close the last buffer and open the catalog against a mock requiring sign-in or an elicitation before listing. Let the user complete or cancel the interaction on the temporary connection, verify the response ID, and verify child cleanup on dismissal.

## 6. Restart on the empty welcome screen has no valid target (medium)

**Evidence.** The previous single-session workflow allowed restart after close. The new empty view has handle zero. New-session handles this case explicitly, but restart always goes through `execute(target, ...)`, which requires a live buffer entry. After closing the last buffer, restart reloads the preset and returns “The session connection changed.” See [restart command](../src/tui.cpp), [welcome selection](../src/tui_sessions.cpp) and [manager restart](../src/session_manager_lifecycle.cpp).

**Acceptance.** After closing the last buffer, run both restart forms with a valid reloaded preset. Open a fresh buffer in the startup directory and honor the reloaded connection mode. An invalid preset leaves the welcome screen usable.

## 7. Queued manual reopen can refer to a buffer that has been erased (high)

**Evidence.** By code inspection, reopening a disconnected buffer on a busy opening connection calls `bind_buffer` and queues its handle. The session remains Failed until its turn in `start_next_open`. Close therefore passes the pending-work check and removes the buffer, leaving the handle in `pending_opens`. When the preceding handshake completes, `buffers_.at(open.handle)` can throw on the executor thread and terminate Mitten. See [manual reopen and removal](../src/session_manager_lifecycle.cpp) and [queue processing](../src/session_manager.cpp).

**Acceptance.** Restart shared sessions A and B from A. Hold A's reopen response, queue a manual reopen of B, and close B before releasing A. Either reject close while queued or cancel B's reservation atomically. Releasing A must leave the process responsive and allow a subsequent open.

## 8. Input entered during remote close can disappear without confirmation (medium)

**Evidence.** By code inspection, the TUI checks the draft before requesting close. The agent may delay its reply. During that interval the buffer remains selectable and the ordinary input path still accepts edits. A successful reply removes the buffer immediately. The confirmation predates any text typed while waiting. See [close confirmation and view removal](../src/tui_sessions.cpp), [input dispatch](../src/tui_input.cpp) and [remote close completion](../src/session_manager.cpp).

**Acceptance.** Use a PTY mock that delays remote close. Attempt to edit the target after closing an initially empty buffer and before releasing the reply. Either prevent further edits to that buffer while close is pending or preserve them through completion. A rejected close restores editing, and other buffers remain editable throughout.

## Re-review at `cffa33e`

Rebuilt `cmake-build-multi-session-final` and ran CTest on macOS. All 230 tests passed, including the four ACP version and connection mode combinations. The original reproductions are covered by the passing regression tests below. Additional mock runs reproduced issues 9–12.

| Original issue | Verified scenario |
| --- | --- |
| 1 | Closing an authentication-required buffer releases the shared handshake, with and without a queued open. |
| 2 | Dedicated loads share one handle through initialization, authentication and replay. A failed attempt releases the reservation. |
| 3 | Failed initialization settles all queued opens and allows a fresh child. |
| 4 | The user can submit a prompt after leaving a pending catalog. Late pages from dismissed or replaced queries are ignored. |
| 5 | A temporary catalog supports ACP v1 sign-in, a request-scoped form and URL review in the picker. Its child exits on dismissal. |
| 6 | Both restart commands work from the welcome screen and use the reloaded connection mode. |
| 7 | Closing a queued manual reopen removes its reservation and lets later opens proceed. |
| 8 | Remote close freezes the target draft and keeps other drafts editable. A refused close restores editing. |

### 9. Replay overflow during manual reopen stalls later opens (high)

**Evidence.** Restart A on a shared connection, then manually reopen detached B. A mock sent 65,537 early updates for B and replied successfully to the load. B reported the replay limit and remained detached. A subsequent open of C stayed at `Initializing ACP v1`. The failure path for a retained buffer clears its pending RPCs, so the late load reply cannot release `connection.opening`. The existing overflow test opens B into a fresh buffer, which takes a different rejection path. See [replay failure](../src/acp_v1.cpp#L272), [pending RPC cleanup](../src/acp_v1.cpp#L929) and [open routing](../src/session_manager.cpp#L352).

**Acceptance.** On shared manual reopen, overflow the replay buffer while A remains attached and C is queued. Discard B's staged history, keep its previous transcript readable, and settle C. A late response for B must neither attach B nor alter C's state. Repeat with C requested after the overflow.

### 10. Restart can send another buffer's session ID with the selected directory (high)

**Evidence.** In a PTY mock, start with `--resume A` in the first directory. Reject that load and also reject a new session in the second directory. Switch to the failed second buffer and run `restart-agent`. Mitten sends `session/load` with A's ID and the second directory, even though that buffer was opened as a new conversation. The TUI stores the restart ID globally and clears it based on the selected buffer's state. See [startup and restart](../src/tui.cpp#L14) and [buffer updates](../src/tui_sessions.cpp#L116).

**Acceptance.** Keep the recovery ID and directory with the buffer or open operation that owns them. In this PTY sequence, retrying the second buffer sends `session/new` in its directory. Returning to the original failed buffer still allows a retry of A in the first directory.

### 11. Restart bypasses the saved-session reservation check (high)

**Evidence.** Restart A on a shared connection, leaving B detached. Load saved B through the catalog into a new handle. A manager probe then confirmed that `reopen` correctly rejects the old B handle, but `restart` on that handle opens B again in a third connection generation. Both live buffers become ready with the same saved ID, so both can submit turns to the same conversation. See [restart and reopen](../src/session_manager_lifecycle.cpp#L128) and [reservation matching](../src/session_manager.cpp#L507).

**Acceptance.** Apply the same reservation check before restarting into a saved ID. Cover both an attached and a still-opening B across connection generations. A rejected restart leaves the existing owner usable and launches no child.

### 12. A turn question can hide a catalog question on the same connection (medium)

**Evidence.** In ACP v2 PTY, leave a turn form pending on A. Open the saved catalog and have the same child ask a request-scoped form before it replies to `session/list`. The picker stays at `Loading sessions`, Enter cannot submit the catalog form, and Escape dismisses the picker and sends a cancellation for the catalog question. `has_catalog_question()` inspects only the front of the session queue, which belongs to the turn. See [question selection](../src/acp_v1.hpp#L80) and [picker interaction routing](../src/tui_sessions.cpp#L305).

**Acceptance.** Allow the catalog question to be answered while the turn question remains pending, or let the user handle the blocking question and return to the same query. Verify the exact request IDs and preserve any unfinished turn-form input.

## Re-review at `ee1e51f`

Rebuilt the macOS executable and ran all 234 registered CTest cases successfully. The regression cases cover issues 9–12: advancement of shared opens after an overflowing manual reopen receives its late reply, buffer-local restart IDs and directories, rejection of restart into an owned or reserved session, and independent turn and catalog answers with retained form edits. An additional ACP v1 manager test exposed the following failure.

### 13. A failed manual reopen leaves an agent permission actionable (high)

**Evidence.** During B's manual reopen on a shared child, the mock sent `session/request_permission` for B before exceeding the replay limit. Once B entered Failed, its published snapshot still contained the permission and the manager rejected a close of B. The request handler admits permissions addressed to the known opening ID. The overflow path cancels elicitations and retains the pending load response for routing, but leaves the permission queue intact. A user can still select an option for the abandoned operation. See [open rejection](../src/acp_v1.cpp#L283), [permission handling](../src/acp_v1_turn.cpp#L269) and [close eligibility](../src/session_manager_lifecycle.cpp#L81).

**Acceptance.** Repeat the overflow regression with an outstanding permission. Verify that the agent receives one cancellation for that inbound request, the stale choice is rejected, B can be closed, and the delayed load response still releases the shared opening slot for C.

## Re-review at `7b7b217`

All 235 registered macOS tests passed. Issue 13's replay-overflow scenario now sends one permission cancellation, rejects the stale choice, allows close and routes the delayed load response so the next open completes. The unit suite also covers a failed cancellation write.

### 14. A rejected startup load leaves its permission actionable (high)

**Evidence.** In an additional ACP v1 startup-resume fixture, the agent sent a permission request for the loading session, then rejected `session/load` with error `-32603`. The session reached Failed with the permission still pending and `has_pending_work()` true. Choosing Allow then emitted a JSON-RPC reply with `outcome: selected` and `optionId: allow` for that request. The initial load has an empty attached ID and does not set `restoring_`, so the error handler sets Failed directly and skips permission cleanup. In shared mode the child can remain connected, and the pending-work check blocks closing the failed buffer. See [load error handling](../src/acp_v1.cpp#L861) and [buffer close](../src/session_manager_lifecycle.cpp#L81).

**Acceptance.** Start with `--resume` in shared mode. Send a permission before a rejected load, keep the child alive and verify one cancelled reply for that permission. Reject its stale UI choice, close the failed buffer, and open a new conversation on the shared connection.

## Re-review at `f69e62f`

Issue 14 is resolved. The original ACP v1 reproduction now reports no pending permission or work after startup load rejection, and selecting the stale option emits no reply. The PTY regression observed exactly one cancellation and opened a fresh session on the same child after closing the failed buffer. Authentication-required and malformed load responses also passed their interaction-cleanup tests. All 238 registered macOS tests passed. This review used mock agents.
