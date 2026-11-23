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
