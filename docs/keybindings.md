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
| Recall older or newer prompts | C-p from the first line, then C-p and C-n |
| Search sent prompts | C-r |
| Move to the start or end of a line | C-a, C-e |
| Delete before or after the cursor | C-h, C-d |
| Cut to the end of a line | C-k |
| Cut to the start of the current line | C-u |
| Cut the previous or next word | C-w, M-d |
| Paste the most recent cut | C-y |

Word cuts use the same word boundaries as M-b and M-f. The character and
word motions, line motions, cuts, paste, and character deletion also work
in text fields, catalog search, and the command and file palettes. In palettes, Up and Down
and C-p and C-n select suggestions. Enter confirms a form field or runs the
selected palette action.

## Sessions and conversation

| Action | Default keys |
| --- | --- |
| Switch buffers or open a saved session | C-x b |
| Browse saved sessions | C-x C-f or C-x C-b |
| Search sessions or fetch the next search page | C-s in the switcher or catalog |
| Remove a highlighted saved session | d, or C-x d while searching |
| Close a buffer and keep its saved history | C-x k |
| Open session settings | C-x c |
| Cycle the agent's session modes | Shift-Tab |
| Open the agent's model picker | M-p |
| Browse Markdown file links | C-x l |
| Select a conversation heading | C-x t, then Up or Down |
| Toggle the selected heading | Enter or Space |
| Scroll the conversation | M-v, C-v, Page Up, Page Down, or mouse wheel |
| Follow new output | M-> or scroll to the end |
| Cancel the current turn | C-c C-c |
| Exit and stop the agent processes | C-x C-c or `M-x quit` |

## Commands and views

| Action | Default keys |
| --- | --- |
| Open the local command palette | M-x |
| Open help | `?` from an empty prompt, or `M-x help` |
| Complete a local command or the first matching agent slash command | Tab |
| Go back one level, close a view, or clear a pending shortcut | Escape or C-g |
| Redraw and keep the draft and scroll position | C-l |

In the help view, use the arrow keys or Page Up and Page Down to scroll.
Tab switches between local help and the agent's slash commands.

## Terminal behavior

Shift-Enter inserts a newline if the terminal sends a distinct CSI u or
xterm modified-key sequence, or a line feed like C-j. Use C-j or C-o if
Shift-Enter sends the same carriage return as Enter. Configure Enter to
send a carriage return if it currently sends a line feed.

Shift-Tab and M-p work at the prompt when the agent is ready and advertises
the ACP `mode` or `model` category, respectively. Each shortcut uses the first
matching setting. In the model picker, Enter applies the choice and opens
the settings list. Escape closes the picker. If your terminal sends plain
Tab for Shift-Tab, rebind `cycle-mode` or use C-x c to see all settings.

## Custom keybindings

Add a `bindings` map to `keybindings.yml` in the
[configuration directory](configuration.md).

```yaml
bindings:
  "F2": session-settings
  "F3": escape
  "C-x s": sessions
  "C-x b": ""
```

Entries add or replace shortcuts. An empty string removes a default
shortcut. Existing bindings to `config` load as `session-settings`.

Use a Control or Meta letter such as `C-t` or `M-s`, a function key from
`F1` to `F12`, or `Shift-Tab`. Separate the two keys of a sequence with one
space. The second key can also be a printable ASCII character. `C-c` can
start a sequence. A key cannot be both a shortcut and a sequence prefix.
Built-in cursor movement, newline, and palette keys are reserved.

The `escape` action follows Escape in views that can be dismissed. It is
bound to C-g by default. Set `"C-g": ""` to remove that alias.

Local commands run from the conversation. Buffer switching, saved session
browsing, and quitting also work during agent questions. Commands that take
an argument open the palette with the command name filled in.

`search-history`, `cycle-mode`, and `select-model` apply at the prompt.
`kill-line-start`, `kill-word-backward`, and `kill-word-forward` apply in
editable text fields. `search-sessions` applies in the switcher and catalog.
`delete-saved-session` applies in the saved session catalog. `redraw` applies
in all views. Custom shortcuts and sequence prefixes take precedence over
the defaults for these actions.

Mitten reads the file at startup. If the file is invalid, Mitten shows an
error above the prompt and uses the defaults.
