# TUI architecture

This reference describes UI responsibilities, view state, input dispatch,
transcript rendering, terminal behavior, and presentation rules.
See [architecture](architecture.md#architectural-invariants) for threading
and ownership constraints, [session lifecycle](session-lifecycle.md#interaction-safety)
for interaction safety, and the [usage guide](../user/usage.md) and
[keybindings](../user/keybindings.md) for user-facing operations.

## UI structure

Use these component names when describing changes to the TUI. The tree
shows the main regions of the normal conversation view.

```text
TUI
├── Transcript area
└── Prompt area
    ├── Prompt header
    │   ├── Working directory
    │   ├── Git branch
    │   ├── Separator
    │   │   └── Activity indicator
    │   └── Context usage
    ├── Prompt input
    │   ├── Prompt marker
    │   └── Draft
    └── Prompt footer
        ├── Settings line
        └── Echo line
```

- **Transcript area** shows the active buffer's conversation and agent
  activity in a scrollable view.
- **Prompt header** shows the primary working directory, Git branch when
  available, a separator, and reported context usage as space permits.
  The **Separator** is the active session's **Activity indicator**. Its
  solid line is subdued when ready and carries a moving highlight during
  a turn. A dashed line carries an activity highlight during setup and a
  warning highlight during cancellation. A static heavy line requests input.
  A static double line signals failure, disconnect, a stopped agent, or
  cancellation timeout. These conditions take precedence over pending input
  and work. Animated states share the existing partial-row updates. The session
  switcher displays a spinner before each running session label.
- **Prompt input** contains the **Prompt marker**, the glyph at the start
  of the first visible input row, and the **Draft**, the text being edited.
- **Prompt footer** groups the **Settings line**, which shows the agent or
  preset and session settings, and the **Echo line**, which can show
  diagnostics, recovery guidance, key hints, temporary messages, a summary of other
  sessions that need attention, and elapsed turn time.

Permission reviews, forms, and URL reviews can replace the prompt input
below the header. When space allows, the transcript stays visible above them.
They appear in a frame whose title names the request and its waiting state.
The frame is omitted below five rows or sixteen columns. Permission guards
record the terminal width rather than the narrower content width.
Pickers and dialogs can fill the transcript area and take keyboard input
while the draft remains visible below. The **Information view** is a bordered
window at the bottom of the transcript area for read-only inspection
(help, status, plan, build information, unanswered prompts, and the quit
confirmation). It is sized to its content, so short content leaves recent
transcript rows visible above it. Debug information uses the same view
without a border and fills the screen.

Local command output uses these destinations:

| Destination | Purpose |
| --- | --- |
| Information view | Read-only, multi-line inspection of local or session state |
| Echo line | Short, transient local command feedback |
| Transcript area | Conversation history, tool activity, interaction requests and responses, and events that need a durable record |

The Information view renders from current snapshots on every frame and
issues no agent requests. Permission reviews and questions take precedence
over ordinary information views. The debug view takes precedence over these
interactions.
[Information view](../../src/tui_information.cpp). The command palette can replace
the prompt input. Short terminals can omit parts of the prompt area.

## Components and data flow

- **Startup and event loop.** `run_tui` passes `Tui` a `TuiEnvironment` with
  the user's configuration and state directories and the terminal size.
  `Tui::run()` connects the FTXUI component from `Tui::component()` to the
  terminal loop and the timer thread between `start()` and `stop()`. The
  [in-process tests](test-strategy.md#in-process-tui-tests) drive the same
  component with their own environment and wake callback.
  [Application interface](../../src/tui_app.hpp), [Event loop](../../src/tui.cpp).
- **Commands.** The TUI calls named `SessionManager` operations with a
  buffer target. The executor checks the target and any in-progress
  connection transition before invoking the session. It then updates
  routes and publishes the updated buffer state. Callers receive
  a single result for dispatch and the requested operation.
  [Manager API](../../src/session_manager.hpp),
  [Command completion](../../src/session_manager.cpp).
- **Publication.** The executor publishes immutable, revisioned
  `SessionSnapshot` values alongside ordered transcript events and
  one-shot results. Publications are per buffer. Repaint notifications
  can coalesce, while unread events accumulate until the UI consumes
  them. A transcript reset supersedes earlier unread events for that
  buffer. Catalog and other result slots hold the latest unread value.
  [Snapshot and publication types](../../src/session_publication.hpp),
  [Publication store](../../src/session_publication_store.cpp).
- **Local commands.** Each descriptor gives one typed command ID its
  external name, help text, argument type, and binding policy. The
  same table drives help, completion order, recovery palette filtering,
  and binding validation. The palette and keybindings parse a command and
  its argument with the same query type. Dispatch resolves the external name
  before executing by ID. A binding without an argument opens the palette
  for a command that accepts one. The agent's advertised slash commands and local
  editing actions have their own dispatch paths.
  [Local command descriptors](../../src/tui_commands.hpp),
  [Command execution](../../src/tui_commands.cpp),
  [Keybinding loader](../../src/keybindings.cpp).
- **Input.** The event handler applies pending publications before
  processing a key. It discards input when the update changes the active
  buffer or replaces the pending interaction. See
  [interaction safety](session-lifecycle.md#interaction-safety) for
  permission-specific guards. Input and rendering derive a short-lived
  view context from the active buffer, current interaction, and overlays.
  Its pane and input target have separate precedence. For example, a
  permission review can remain visible while the recovery palette takes
  input. Transcript display commands stay available while a permission or
  elicitation below the transcript owns input. A form keeps Shift-Tab for
  field navigation, also as the first stroke of a custom sequence. The
  recovery palette lists these commands while an interaction is pending.
  When the interaction ends, the palette keeps the selected command by name
  and accepts no selection until the new list has been drawn. A click above the interaction toggles a transcript
  heading. None of these change the interaction state.
  Prefix hints use the same binding availability as key dispatch.
  Input and rendering derive the context again after replaying deferred
  file-picker input.
  Configurable bindings map keys and chords to actions. The default
  `C-c` prefix groups session and agent operations. `C-x` groups view
  changes, copying, external editing, and exit. `C-g` or Escape clears a
  pending prefix. Configured transcript paging changes the viewport while
  the prompt, search, or inline interaction keeps input focus. Physical
  Page Up and Page Down page the request when an interaction is visible.
  The switcher's direct paging keys apply to its own rows.
  With `always-confirm-quit` enabled, the quit command always opens a
  confirmation. By default it checks all open buffer snapshots for `Running`,
  `Cancelling`, or a pending permission request or elicitation. The
  confirmation takes input precedence while the TUI continues to apply
  publications. It lists the affected sessions from the current snapshots
  on each render.
  The session title field is a buffer control. It keeps input precedence
  over the switcher, conversation, and pending interactions until Enter
  sends the title or Escape cancels. The switcher keeps its selection and
  scope, and the buffer keeps its draft. The TUI closes the field once the request
  is sent and shows a pending notice. The manager publishes title outcomes
  apart from buffer publications, so the saved title or the agent error
  reaches the echo line even after the sending catalog is gone.
  Row mutations are available outside the switcher's search and title
  fields. Saved-session deletion requires a displayed review and a
  matching saved row on the current catalog before confirmation. The
  manager also checks for open buffers and pending opens for that session.
  [Title editor](../../src/tui_catalog.cpp).
  Activity and timer ticks redraw only the changed rows or cells outside
  the overlay, with the input cursor preserved.
  [View context rules](../../src/tui_view_context.hpp), [Dispatch](../../src/tui_input.cpp),
  [Default bindings](../user/keybindings.md).
- **Vi mode.** With `editing-mode: vi`, the dispatcher offers each key to
  the vi layer after deriving the view context. The layer consumes the key,
  or translates it to the event that the ordinary view handlers expect, so
  their guards still apply. It leaves the second key of a pending sequence,
  custom bindings, and text fields to the ordinary handlers.
  Normal mode ignores unknown keys instead of inserting them. Each buffer owns
  its mode and undo history, and sending a prompt resets both. The draft engine
  has no view dependencies. It returns an action for commands that act on
  the conversation or a view.
  [Draft engine](../../src/vi_prompt.cpp), [Vi input and rendering](../../src/tui_vi.cpp),
  [Vi keys](../user/keybindings.md#vi-mode).
- **Drafts.** The TUI prompt input holds the active draft and cursor.
  Buffer switches save them in the outgoing view and restore them from
  the incoming view. Closing a buffer or applying an editor result
  resolves the draft by its owning handle.
  [Buffer selection](../../src/tui_sessions.cpp) ·
  [Editor results](../../src/tui_commands.cpp)
- **Rendering and transcript.** The renderer combines the active snapshot
  with local view state. The session publishes ordered events and the TUI
  keeps the transcript for each buffer. `TranscriptContent` merges message
  chunks and updates activities by identity. The TUI transcript owns cached
  rows, detail expansion, scroll position, search, and link discovery.
  The transcript, permission review, and tool browser share the activity
  presentation helpers for headings and diffs. Permission review prioritizes
  command arguments, directories, and paths and can show the full raw input.
  The agent reply layout reuses stable rows and reflows the tail as Markdown
  arrives.
  Inactive views keep consuming their own events. Each session records its
  monotonic start and end timestamps at prompt dispatch and settlement.
  The renderer reads those timestamps from the active snapshot and
  samples elapsed time independently of session publications.
  [Rendering](../../src/tui_render.cpp), [Prompt area](../../src/tui_prompt.cpp),
  [Transcript model](../../src/transcript_content.cpp),
  [Transcript view](../../src/tui_transcript.cpp),
  [Transcript layout](../../src/tui_transcript_layout.cpp),
  [Activity presentation](../../src/tui_tool_details.cpp),
  [Markdown layout](../../src/tui_markdown.cpp).
- **Terminal styles.** Transcript rows cache semantic roles alongside text
  and layout metadata. Row rendering applies those roles and overlays for
  selection and search matches. The style mapping resolves terminal colors
  and attributes at draw time, so the same cached rows serve each color
  depth. The prompt marker, activity indicator, echo line, prefix hints,
  and menus also use the shared mapping.
  [Row rendering](../../src/tui_rows.cpp), [Style mapping](../../src/tui_style.cpp).
- **Presentation glyphs.** [`tui_glyphs.hpp`](../../src/tui_glyphs.hpp)
  defines the named marks and spinner frames rendered by the TUI.
  Renderers control spacing and measure display width in terminal columns.
  Row style spans and copied-text offsets use UTF-8 byte offsets. The
  prompt header separator and every spinner frame must occupy one column
  so animation can redraw the same cells in place.
- **External commands.** The TUI unsubscribes and restores terminal I/O
  before invoking an editor, pager, foreground opener, or reviewed terminal
  sign-in command in the foreground process group. Prompt editing captures a TUI
  frame before the handoff and paints it in the alternate screen with
  ordinary input modes. It batches the screen switch and frame with
  synchronized output when the terminal supports it. Terminal editors
  can redraw and change modes. Mitten restores the saved terminal settings
  when the editor exits and restores the screen on handled job-control and
  termination signals. It resubscribes and reads accumulated
  publications when the command returns. The editor and pager use the
  invoking buffer's directory. An editor result applies only to the
  originating buffer and edit operation if its draft still matches.
  Named [launchers](../user/configuration.md#launchers) resolve built-ins
  from the invoking snapshot before dispatch. They share the foreground
  handoff and background process runner with link openers. Only link
  resolution appends a target. Background children start in separate OS
  sessions with null standard streams. The runner reaps them independently
  of ACP buffer lifetime and routes launcher failures to local notices.
  [External commands](../../src/tui_links.cpp),
  [Background runner](../../src/link_openers.cpp),
  [Terminal handoff](../../src/tui.cpp),
  [Interactive process](../../src/interactive_command.cpp),
  [Editor](../../src/tui_commands.cpp) and [pager](../../src/tui_links.cpp),
  [External command settings](../user/configuration.md#external-commands).
- **Clipboard and trace export.** Each operation has its own
  `SingleFlightTask`. The worker publishes one result and wakes the UI.
  The UI releases the slot when it consumes the result. On teardown,
  clipboard copying observes a stop request, and trace export runs to
  completion. The helper joins the worker before releasing its storage.
  [Worker](../../src/tui_single_flight.hpp), [Clipboard](../../src/tui_input.cpp),
  [Trace export](../../src/tui_debug.cpp).

## Presentation rules

Agent reply rows style supported Markdown links with `StyleRole::MarkdownLink`
(a foreground color plus underline, so monochrome terminals keep a cue). The
spans come from the same extractor as the `C-x l` picker, so unsupported
targets, inline code, and fenced code stay plain. The raw Markdown text stays
visible and copyable.

Continuation lines align with the draft text on the first visible input row.
During a session interaction the transcript keeps its own viewport, and
permission details can expand to use the body of the screen. Keyboard input
goes to the active interaction. The mouse wheel scrolls the region under the
pointer. In a form, Tab moves focus between fields and explicit actions.
Session settings, session options, and prompt snippets show each value below
its label and keep both rows visible when the field has focus. A blank row
separates the fields from the bracketed actions. On the review screen, the
focus marker sits beside the label and reverse video covers the value. In
the choice list, reverse video covers the focused choice text and the choice
mark identifies the recorded value. In session settings, a choice description
appears below the focused choice when provided.
Long previews keep the beginning of the value or, for workspace directories,
the end of the path. Text fields open the full value for editing.
`FormEditor` implements both layouts. The TUI selects the active form,
supplies headings, action labels, and shared line editing, and finishes the
form with the action that the editor returns. Session options supply hooks
that replace system prompt fields, add directory fields, and resolve the
new-session working directory. While that field is edited, the TUI shows the
palette's directory and worktree candidates below the input.
[Form editor](../../src/tui_form_editor.cpp), [Form flow](../../src/tui_form.cpp),
[Form editor tests](../../tests/tui_form_editor_test.cpp).

The prompt footer stays at the bottom as the draft grows. The settings line
resolves labels from the reported categories and current choices. Available
width determines which optional fields fit. The echo line keeps the duration
of the last measured turn for the buffer.

The header conveys routine session status. After cancellation completes, the separator returns to its idle line and the
final duration stays visible. The echo line retains diagnostics and recovery hints. At the right, before the elapsed time, a notice
counts inactive buffers that are waiting (pending permission, question, or
sign-in) and buffers with an unseen turn completion. The notice reuses the
switcher's per-buffer state: a view records the completed-turn count it has
shown, and visiting the buffer updates it. A waiting buffer is not also
counted as completed. The active buffer's status and hint keep their
space, and the notice uses only the width that remains. When both counts do
not fit, the waiting count is kept in preference to the completed count.
Each count starts with its own marker (`glyph::NOTICE_WAITING` or
`glyph::NOTICE_UNSEEN`) so the two remain distinct without color, and
uses a bold warning or success style.
[Notice](../../src/tui_sessions.cpp),
[Echo line](../../src/tui_prompt.cpp).

Ordinary reply text and bold tool action labels use the terminal's default
foreground. Settings and echo lines use the default background; the agent
name and certain setting values use semantic foreground colors. User messages
and pinned prompt previews use paired foreground and background colors on
terminals with 256 colors or more. They use terminal defaults with a smaller
palette. The prompt header and new-session directory picker, in the palette
and the options form, use the same
colors for working directories and Git branches. The picker shows
`detached HEAD` in the default foreground and marks the focused row at its
left edge. Hint descriptions use a secondary foreground where styled
separately from shortcuts. Prefix hints appear in a bordered overlay. Compact activity
summaries emphasize outcome labels and color the counts. Selection and search
matches use reverse video. A nonempty `NO_COLOR` disables palette colors
while preserving emphasis, selection, and animation.

## Terminal constraints

Layout is specified for terminals of at least 80 columns by 24 rows. See the
[supported terminal size](specification.md#supported-terminal-size) for the
policy below that size. Do not add layout code, checks, or tests for smaller
terminals. Keep authorization and identity guards independent of layout.

CMake substitutes patched FTXUI source for synchronized frame output, a
steady cursor, and distinct CR and LF input. The cursor is a block, or a bar in vi Insert mode.
Upstream source changes
can break configuration or alter terminal behavior. Keep the workaround
review in [#43](https://github.com/hideoki/mitten/issues/43) separate from
the current behavior.

[Frame output patch](../../cmake/FtxuiSynchronizedOutput.cmake) ·
[Input parser patch](../../cmake/FtxuiDistinctReturn.cmake)

## Verification

Use component tests for semantic roles, layout, transcript behavior, and
search. Use PTY tests for key dispatch, asynchronous interaction replacement,
focus, terminal bytes, and handoff behavior. See
[test strategy](test-strategy.md#test-responsibilities).

[Keybinding PTY tests](../../tests/tui_keybindings_test.py) ·
[Transcript tests](../../tests/tui_transcript_test.cpp) ·
[External-terminal PTY tests](../../tests/tui_external_terminal_test.py)
