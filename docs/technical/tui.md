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

- **Transcript area** shows the active buffer's scrollable conversation and
  agent activity.
- **Prompt header** shows the primary working directory, Git branch, separator,
  and reported context usage when available and space permits. The **activity
  indicator** moves along the separator while the agent processes or cancels a
  turn. It is hidden while a permission request or question awaits a response.
  The session switcher uses a **spinner** beside the buffer status when a turn
  is running or cancelling and there is room for the spinner. Both animations
  are hidden if cancellation times out.
- **Prompt input** contains the **prompt marker**, the glyph on the first
  visible input row, and the **draft**, the text being edited.
- **Prompt footer** contains the **settings line** and the **echo line**. The
  settings line shows the agent name, or the preset or command name when the
  agent does not report a name, along with available session settings. The echo
  line can show session status, key hints, temporary messages, and turn duration.

Permission reviews, inline question forms, and URL reviews can replace the
prompt input below the header. The transcript stays above them when space
permits. Views such as the session switcher and the tool browser can occupy the
transcript area and handle input while the draft remains visible below. The
command palette replaces the prompt input while it is open. In short terminals
the layout can omit the header, settings line, or prompt input.

## Components and data flow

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
  and binding validation. Dispatch resolves the external name before
  executing by ID. The agent's advertised slash commands and local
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
  input. Prefix hints use the same binding availability as key dispatch.
  Input and rendering derive the context again after replaying deferred
  file-picker input.
  Configurable bindings map keys and chords to actions. The default
  `C-x` prefix groups buffer, session lifecycle, and view shortcuts.
  `C-c` groups agent settings and turn cancellation. `C-g` or Escape clears
  a pending prefix.
  Activity and timer ticks redraw only the changed rows or cells outside
  the overlay, with the input cursor preserved.
  [View context rules](../../src/tui_view_context.hpp), [Dispatch](../../src/tui_input.cpp),
  [Default bindings](../user/keybindings.md).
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
  [Activity presentation](../../src/tui_tool_details.cpp),
  [Markdown layout](../../src/tui_markdown.cpp).
- **Terminal styles.** Transcript rows cache semantic roles alongside text
  and layout metadata. Row rendering applies those roles and overlays for
  selection and search matches. The style mapping resolves terminal colors
  and attributes at draw time, so the same cached rows serve each color
  depth. The prompt marker, activity indicator, echo line, prefix hints,
  and menus also use the shared mapping.
  [Row rendering](../../src/tui_rows.cpp), [Style mapping](../../src/tui_style.cpp).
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

Continuation lines align with the draft text on the first visible input row.
During a session interaction, the transcript keeps its own viewport when
visible. Expanded permission details can use the space otherwise allocated
to the transcript. Keyboard input
goes to the active interaction. The mouse wheel scrolls the region under the
pointer. In a form, Tab moves focus between fields and explicit actions.
Session options and prompt snippets use the existing review and edit controls.

The prompt footer stays at the bottom as the draft grows. The settings line
resolves labels from the reported categories and current choices. Available
width determines which optional fields fit. The echo line shows elapsed time
for the current measured turn or the duration of the latest measured turn
after it ends.

Ordinary reply text and bold tool action labels use the terminal's default
foreground. Settings and echo lines use the default background; the agent
name and certain setting values use semantic foreground colors. User messages
and pinned prompt previews use paired foreground and background colors on
terminals with 256 colors or more. They use terminal defaults with a smaller
palette. The prompt header distinguishes the working directory from the Git
branch. Hint descriptions use a secondary foreground where styled separately
from shortcuts. Prefix hints appear in a bordered overlay. Compact activity
summaries emphasize outcome labels and color the counts. Selection and search
matches use reverse video. A nonempty `NO_COLOR` disables palette colors
while preserving emphasis, selection, and animation.

## Terminal constraints

CMake substitutes patched FTXUI source for synchronized frame output, a
steady block cursor, and distinct CR and LF input. Upstream source changes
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
