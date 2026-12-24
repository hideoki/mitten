# Keybindings

`C-` means Control. `M-` means Meta, typically Alt or Option configured to
send Escape. `M-x help` or `?` from an empty prompt lists active shortcuts.
[Usage guide](usage.md)

## Prompt editing

| Action | Default keys |
| --- | --- |
| Send the prompt | Enter |
| Insert a newline | C-o, C-j, or Shift-Enter |
| Edit the draft in an external editor | C-x C-e |
| Move one character left or right | C-b, C-f, or Left and Right |
| Move by word | M-b, M-f |
| Move by line | Up and Down, or C-p and C-n outside history |
| Recall older or newer prompts in this session | C-p from the first line, then C-p and C-n |
| Search sent prompts across sessions | C-r at the prompt |
| Move to the start or end of a line | C-a, C-e |
| Delete before or after the cursor | C-h, C-d |
| Cut to the end of a line | C-k |
| Cut to the start of the current line | C-u |
| Cut the previous or next word | C-w, M-d |
| Paste the most recent cut | C-y |

Word cuts use the same word boundaries as M-b and M-f. The character, word,
and line-boundary shortcuts also work in form fields, session searches, the
session title field, and the command and file palettes. These inputs share one cut buffer. A masked
field keeps cuts within that field until focus moves. In palettes, Up and
Down or C-p and C-n select suggestions.

## Sessions and conversation

| Action | Default keys |
| --- | --- |
| Start a new session in an optional directory | C-c n |
| Review options before starting a new session | C-c o |
| Switch between open sessions or open a saved session | C-c b |
| Close the current session and keep its saved history | C-c k |
| Rename the current session | C-c r |
| Reopen a disconnected session | C-c u |
| Cycle transcript detail levels in the current session | Shift-Tab |
| Copy the agent's reply as Markdown | C-x w |
| Copy the nearest fenced code block in the reply | C-x C-w |
| Inspect tool calls and diffs | C-x u |
| Browse Markdown links | C-x l |
| Select a conversation heading | C-x t, then Up or Down |
| Toggle the selected heading | Enter or Space |
| Start transcript search forward or backward | C-s or C-x C-r |
| Find the next or previous match during transcript search | C-s or C-r |
| Keep the transcript search position | Enter |
| Cancel transcript search and restore the previous position | Escape, C-g, or C-c |
| Page up in the transcript | M-p or Page Up |
| Page down in the transcript | M-v, C-v, or Page Down |
| Copy the selected transcript text | M-w after dragging in the transcript |
| Clear the transcript selection | C-g or Escape |
| Follow new output | M-> or scroll to the end |
| Exit and stop the agent processes. Confirms when there is unfinished session work or [`always-confirm-quit`](configuration.md#mitten-settings) is enabled. | C-x C-c or `M-x quit` |

During an agent interaction, use M-p, M-v, C-v, or the mouse wheel over
the transcript to scroll it. Page Up and Page Down scroll the request.
Use Tab and Shift-Tab to move between form fields. Up and Down or C-p and
C-n also work.
[Respond to the agent](usage.md#respond-to-the-agent)

## Session switcher

| Action | Default keys |
| --- | --- |
| Select a row | C-p / C-n or Up / Down |
| Page through rows | M-p / M-v or Page Up / Page Down |
| Switch to an open session, reopen a saved session, or activate the New session row | Enter |
| Create a session | n |
| Close the selected open session and keep its saved history | C-d |
| Review deletion of the selected saved session | D, then y to confirm |
| Rename the selected session | r |
| Review options before opening | e or Shift-Enter |
| Start search or fetch the next page while searching | C-s |
| Change the directory scope | Tab |
| Leave search, then close the switcher when a conversation is open | Escape or C-g |

In the search and title fields, printable keys enter text, C-d deletes the
next character, and C-k cuts to the end of the line. Leave the field
before closing, renaming, or deleting a session from the list. The switcher
keeps the selected session when you leave search.

## Agent settings and execution

| Action | Default keys |
| --- | --- |
| Open session settings | C-c c |
| Show session status | C-c i or `M-x status` |
| Show account usage limits | `M-x quota` |
| Cycle the agent's session modes | C-c m or `M-x cycle-mode` |
| Open the agent's model picker | C-c p |
| Cancel the current turn | C-c C-c |

`C-c` groups session and agent operations. `C-x` groups view changes,
copying, external editing, and exit.

`C-c m` and `C-c p` use the first setting with the ACP `mode` or
`model` category, respectively. In the model picker, Enter applies the choice
and opens the settings list. Escape closes the picker. Settings can also change
[during a turn](usage.md#session-settings).

Pause for half a second after `C-x` or `C-c` to see the available
second keys and their action names. Complete the sequence or press
`C-g` or Escape to clear the prefix. The list reflects your configured
bindings and the current view.

## Commands and views

| Action | Default keys |
| --- | --- |
| Open the local command palette | M-x |
| Open help | `?` from an empty prompt, or `M-x help` |
| Complete a local command, a [new session directory](usage.md#open-and-switch-sessions), or the first matching agent slash command | Tab |
| Inspect queued attachments in the current session | `M-x attachments` |
| Remove the selected attachment | Delete or d in the attachment list |
| Go back one level, close a view, or clear a pending shortcut | Escape or C-g |
| Redraw and keep the draft and scroll position | C-l |

In help, status, plan, build information, unanswered prompts, and debug
information, use the arrow keys or Page Up and Page Down to scroll. Press
`w` or `M-w` to copy the full text, and Escape or `C-g` to close the view.
In help, Tab switches between local help and the agent's slash commands.

## Vi mode

Vi mode is experimental. Set `editing-mode: vi` in
[`config.yml`](configuration.md#mitten-settings), or launch with `--vi`.
The status row shows the mode and the keys of an unfinished command.

Prompts start in Insert mode, which keeps the
[prompt editing keys](#prompt-editing) above. Escape enters Normal mode. Enter
sends the prompt from both modes. In Normal mode, C-j or Shift-Enter moves down
instead of adding a line. Switch to Insert mode before you paste: Normal mode
runs pasted text as commands.

### Prompt in Normal mode

| Action | Keys |
| --- | --- |
| Insert | i, a, I, A, o, O |
| Move | h, j, k, l, w, b, e, ge, W, B, E, gE, 0, ^, $, gg, G, {, }, % |
| Find a character in the line | f, F, t, T, then ; and , |
| Delete, change, or yank | d, c, y with a motion or text object, or dd, cc, yy |
| Text objects | i or a with w, W, p, a quote, or a bracket. b and B stand for ( and { |
| Shortcuts | x, X, D, C, s, S, Y, r, ~, J |
| Put the last cut | p, P |
| Undo, redo, or repeat a change | u, C-r, . |
| Select characters or lines | v, V, then an operator, u, U, ~, r, J, p, or o to switch ends |
| Skip the cut buffer, or also copy to the system clipboard | `"_`, `"+` before a command |
| Recall older or newer prompts | k from the first line, j from the last line |

At the prompt, a Meta key without a binding acts as Escape followed by that key,
because terminals send both the same way. M-b, M-f, M-d, and bound keys such as
M-x, M-p, M-v, and M-w keep their meaning, so pause after Escape before you type
one of those letters.

Counts work before commands and motions, as in `3w` or `d2w`. Vi mode and the
other inputs share one cut buffer.

### Conversation and commands in Normal mode

| Action | Keys |
| --- | --- |
| Scroll by half a page, a page, or a line | C-u and C-d, C-b and C-f, C-y and C-e |
| Go to the start of the conversation or follow new output | gg and G while the draft has one line |
| Search forward or backward | / or ?, then Enter |
| Find the next match in the same or opposite direction | n, N |
| Select a heading. Expand or collapse all details | za, zR, zM |
| Browse links | gx |
| Open the local command palette | : |
| Quit, with the usual confirmation | ZZ, ZQ, or `:q` |

An empty search repeats the last one. After `:`, Mitten accepts its own command
names and these names from Vim: `q`, `qa`, `wq`, `x`, `h`, `ls`, `b`, `buffers`,
`bd`, and `enew`. Shortcuts that start with C-x, C-c, or Meta work in both modes.

### Other views

These keys apply in the session switcher, help, tool details, links, settings,
reviews, and heading selection.

| Action | Keys |
| --- | --- |
| Move by a row, half a page, or a page | j and k, C-d and C-u, C-f and C-b |
| Go to the first or last row | gg, G |
| Go back or close the view | q, except in reviews and agent requests |
| Search sessions, or close the selected open session | / and d in the switcher |
| Toggle the selected heading | za, zo, zc |
| Copy the full text | y in help and other information views |

Text fields, such as the search and title fields, have no Normal mode. Your
[custom keybindings](#custom-keybindings) take precedence over vi keys.

### Differences from Vim

There are no named registers, macros, marks, Replace mode, block selection, or
indent operators. `"+p` does nothing because Mitten does not read the clipboard.
Use the terminal's paste key in Insert mode. `N%` does not jump, and
a counted `a` or `i` text object uses only the first object.

## Terminal behavior

Shift-Enter inserts a newline if the terminal sends a distinct CSI u or
xterm modified-key sequence, or a line feed like C-j. Use C-j or C-o if
Shift-Enter sends the same carriage return as Enter. Configure Enter to
send a carriage return if it currently sends a line feed.

In the session switcher, Shift-Enter reviews the
options for a saved session when the terminal sends a distinct modified-key
sequence. Press `e` outside search to review the same options.

Shift-Tab cycles transcript detail while you edit the prompt, select a
conversation heading, or review a permission request or URL question. In
forms, Shift-Tab moves to the previous field instead. Tab still completes
commands. If your terminal sends
plain Tab for Shift-Tab, bind `cycle-all-details` to another key or run it
from the command palette.

## Custom keybindings

Add a `bindings` map to `keybindings.yml` in the
[configuration directory](configuration.md).

```yaml
bindings:
  "F2": session-settings
  "F3": escape
  "C-x s": switch-session
  "C-x g": launcher git
  "C-c b": ""
```

Entries add or replace shortcuts. An empty string removes a default
shortcut. Existing bindings to `config` load as `session-settings`. Add
`"C-x c": session-settings` to keep the previous settings shortcut.

Use a Control or Meta letter such as `C-t` or `M-s`, a function key from
`F1` to `F12`, or `Shift-Tab`. Separate the two keys of a sequence with one
space. The second key can also be a printable ASCII character. `C-c` can
start a sequence. A key cannot be both a shortcut and a sequence prefix.
Built-in cursor movement, newline, and palette keys are reserved.

The `escape` action follows Escape in views that can be dismissed. It is
bound to C-g by default. Set `"C-g": ""` to remove that alias.

Local commands run from the conversation. Switching sessions, browsing saved
sessions, quitting, and the transcript detail-level commands also work during
agent questions.

Commands that take an argument open the palette with the command name filled
in. To run the command directly, add the argument after its name, as you would
type it after `M-x`. Everything after the command name is the argument, so
spaces need no extra quoting.

```yaml
bindings:
  "C-x g": launcher git
  "C-x f": launcher files
  "F2": snippet code review
  "F3": launcher
```

Here `F3` opens the palette to choose a [launcher](configuration.md#launchers).
Launcher and snippet names must match exactly. Mitten looks them up when you
press the shortcut and reports a missing name. An argument for a command that
takes none makes the file invalid.

`search-history`, `cycle-mode`, and `select-model` apply at the prompt.
Bind `"Shift-Tab": cycle-mode` to restore the previous mode shortcut.
During transcript search, `search-history` finds the previous transcript match.
`kill-line-start`, `kill-word-backward`, and `kill-word-forward` apply in
editable text fields. `search-sessions` searches open and saved sessions in the switcher, and searches forward in the conversation.
`search-transcript-backward` starts or repeats backward transcript search.
`transcript-page-up` and `transcript-page-down` scroll the transcript,
including during a search or an inline agent request. The switcher's
direct paging keys also work when you rebind the transcript shortcuts.
`delete-saved-session` opens deletion review for the selected saved session
outside search. `redraw` applies in all views. Custom shortcuts and sequence
prefixes take precedence over the defaults for these actions.

To restore the former transcript, model picker, and conversation session
shortcuts, use these entries.

```yaml
bindings:
  "M-v": transcript-page-up
  "M-p": select-model
  "C-x b": switch-session
  "C-x k": close-session
  "C-x d": delete-saved-session
```

Mitten reads the file at startup. The file has no editing mode setting. Use
[`editing-mode`](configuration.md#mitten-settings) in `config.yml`. If the file is invalid, Mitten shows an
error above the prompt and uses the defaults.
