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
| Switch between open sessions or open a saved session | C-x b |
| Close the selected open session | C-k in the switcher outside search |
| Review a saved session's options before opening | Shift-Enter, or e outside search |
| Search sessions or load the next page of saved sessions | C-s in the switcher |
| Remove a highlighted saved session | d, or C-x d while searching |
| Rename the highlighted open or saved session | r in the switcher outside search |
| Rename the current session | `M-x rename-session` |
| Close a session and keep its saved history | C-x k |
| Cycle transcript detail levels in the current session | Shift-Tab |
| Browse Markdown links | C-x l |
| Select a conversation heading | C-x t, then Up or Down |
| Toggle the selected heading | Enter or Space |
| Start transcript search forward or backward | C-s or C-x C-r |
| Find the next or previous match during transcript search | C-s or C-r |
| Keep the transcript search position | Enter |
| Cancel transcript search and restore the previous position | Escape, C-g, or C-c |
| Scroll the conversation | M-v, C-v, Page Up, Page Down, or mouse wheel |
| Copy the selected transcript text | M-w after dragging in the transcript |
| Clear the transcript selection | C-g or Escape |
| Follow new output | M-> or scroll to the end |
| Exit and stop the agent processes. Confirms when there is unfinished session work or [`always-confirm-quit`](configuration.md#mitten-settings) is enabled. | C-x C-c or `M-x quit` |

During an agent interaction, use M-v and C-v to scroll the transcript and
Page Up and Page Down to scroll the request. Use Tab and Shift-Tab to move
between form fields. Up and Down or C-p and C-n also work.
[Respond to the agent](usage.md#respond-to-the-agent)

## Agent settings and execution

| Action | Default keys |
| --- | --- |
| Open session settings | C-c c |
| Show session status | C-c i or `M-x status` |
| Show account usage limits | `M-x quota` |
| Cycle the agent's session modes | C-c m or `M-x cycle-mode` |
| Open the agent's model picker | C-c p or M-p |
| Cancel the current turn | C-c C-c |

`C-x` groups shortcuts for switching sessions, managing sessions, and
changing views. `C-c` groups agent settings and turn cancellation. `M-p`
remains a model picker alias.

`C-c m` and `C-c p` use the first setting with the ACP `mode` or
`model` category, respectively, when the agent is ready. In the model picker,
Enter applies the choice and opens the settings list. Escape closes the picker.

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
  "C-x b": ""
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
agent questions. Commands that take
an argument open the palette with the command name filled in.

`search-history`, `cycle-mode`, and `select-model` apply at the prompt.
Bind `"Shift-Tab": cycle-mode` to restore the previous mode shortcut.
During transcript search, `search-history` finds the previous transcript match.
`kill-line-start`, `kill-word-backward`, and `kill-word-forward` apply in
editable text fields. `search-sessions` searches open and saved sessions in the switcher, and searches forward in the conversation.
`search-transcript-backward` starts or repeats backward transcript search.
`delete-saved-session` applies to a selected saved session in the switcher. `redraw` applies
in all views. Custom shortcuts and sequence prefixes take precedence over
the defaults for these actions.

Mitten reads the file at startup. If the file is invalid, Mitten shows an
error above the prompt and uses the defaults.
