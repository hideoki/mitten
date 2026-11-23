# Usage

Start mitten from the directory you want the agent to work in. Put `--` before
the agent command to pass its arguments through unchanged.

```sh
./build/mitten -- my-agent-acp --agent-option 'argument with spaces'
```

If the Codex ACP adapter is on your `PATH`, start it with the following command.

```sh
./build/mitten -- codex-acp
```

Run `mitten --build-info` from the shell or `M-x build-info` in mitten to
see the version, build type, Git branch and commit, UTC build time, and
compiler name and version.

To debug ACP traffic, pass `--protocol-log=<filename>` before `--` or the
preset name.

```sh
./build/mitten --protocol-log=acp.log -- codex-acp
```

Mitten appends one line per complete frame. Each line starts with a
connection generation in brackets, followed by `->` for messages to the
agent or `<-` for messages from it. One file can record multiple children
and restarts. Mitten reports file errors as transport failures. New log
files have owner-only permissions. Raw payloads can contain prompts, file
contents, and credentials.

To try a new text conversation using the ACP v2 preview, start an agent that
supports v2 with this option.

```sh
./build/mitten --acp-v2 -- codex-acp
```

Mitten uses ACP v1 by default. Set `acp-version` in `config.yml` to choose a
startup version. `--acp-version 1` or `--acp-version 2` overrides the file.
`--acp-v2` is a shortcut for `--acp-version 2`. If the agent selects v1 during negotiation,
Mitten restarts it with the full v1 initialization. The v2 preview supports
text streaming, foreground cancellation, browsing and reopening saved
sessions, editing session settings, and attaching files. It also displays
reported context usage, plans, agent commands, and live tool details. It
also supports form and URL questions. Use `M-x tools` to inspect streamed output and structured file changes. Use v1
for preset MCP servers, system prompts, extra workspace roots, sign-in, and
tool permission prompts.

When an ACP v2 agent reports background work, the status hint shows its count.
Use `M-x background` to browse that work or `M-x tools` to inspect the full
activity history. Press Enter to see details. Press `x` on an item that the
agent allows you to stop. The displayed status updates when the agent reports
the outcome. Terminal output is shown as plain text, with up to 256 KiB kept
per terminal.

With ACP v2, press Enter to send follow-up prompts while the agent is working.
The agent can insert a follow-up immediately or hold it and insert it later
in arrival order. The indicator next to the prompt counts submissions still
awaiting an acceptance response. A prompt appears in the conversation when
the agent reports its insertion. Press C-c C-c to cancel foreground work and
withdraw prompts that the agent received before cancellation and has yet to
insert.

After a disconnect, use `M-x reopen-session` to reconnect the buffer. Use
`M-x retry-prompt` to review prompts with uncertain delivery and
`M-x retry-prompt NUMBER` to resend one in its original session. Mitten
resends the original blocks and, for ACP v2, the same idempotency key.
The agent may run a resent prompt again. Unanswered prompts stay in memory
for the current Mitten process.

Use `M-x auth` to list the agent's sign-in methods and `M-x auth ID` to select
one. If the agent offers no method, sign in with the agent directly and use
`M-x restart-agent`.

For terminal sign-in, review the extra arguments and environment overrides and
press `y` to start or Escape to cancel. The sign-in program runs in your
terminal. Mitten reconnects after a successful exit and retries any pending
session creation or reopen. If a session was already open, mitten reopens it
when the agent supports reopening, or starts a new session otherwise.
Use an executable agent or script to enable terminal sign-in. Common shell and
remote-command wrappers disable the capability.

Use `M-x logout` if the agent supports ACP sign-out. Logout and terminal
sign-in require every buffer on the affected connection to be idle and free
of pending questions. With dedicated connections, other children can keep
working. The agent decides whether its open sessions remain usable after
signing out.
Use `M-x auth ID` to sign in again. Mitten retries a new or reopened session
that was waiting for sign-in. You can repeat other operations after signing in.

## Mitten configuration

At startup, Mitten creates `~/.config/mitten/config.yml` if it is missing.
An absolute `XDG_CONFIG_HOME` places the file at `$XDG_CONFIG_HOME/mitten/config.yml`.
The new file contains one setting.

```yaml
spinner-type: braille
```

Choose `braille` for the default animation, `line` for an ASCII spinner
(`|`, `/`, `-`, `\`), or `circle` for rotating half-filled circles (`◐`, `◓`, `◑`, `◒`).
Restart Mitten to apply changes. Mitten reports invalid spinner names and uses
the default animation.

Add `acp-version: 2` to try ACP v2 on startup. The default is `1`. For a
single launch, use `mitten --acp-version 1 PRESET` or `mitten --acp-version 2 PRESET`.

Set `editor`, `pager`, or `open-url-cmnd` to choose the external commands.
Use a string for an executable without arguments or a list with the
executable followed by each argument. Mitten passes the file path or URL
as the final argument.

```yaml
editor: [code, --wait]
pager: [less, -R]
open-url-cmnd: open
```

The URL opener in this example is for macOS. Mitten uses `open` on macOS
and `xdg-open` on Debian by default. The opener runs in the background.

## Agent presets

Add presets to the `agents` section of `config.yml`.

```yaml
agents:
  codex:
    command: codex-acp
    env:
      NO_BROWSER: "1"
```

Start the preset with `./build/mitten codex`. Only `command` is required. Each
item in `args` becomes one argument. Values in `env` override the environment
of the agent process.

For presets, Mitten checks `config.yaml`, `config.yml`, and `config.json` in
that order. A `config.yml` containing only Mitten settings lets Mitten
continue to `config.json` for presets.

### Connection mode

The default `connection-mode: shared` uses one agent child for the open
buffers. The agent determines whether its turns run concurrently. Set
`connection-mode: per-session` for an agent limited to one session per child.

```yaml
agents:
  isolated:
    command: my-agent-acp
    connection-mode: per-session
```

Each dedicated child initializes independently and may require sign-in.
Opening a saved conversation requires an agent that can reopen its history
from a fresh process. Explicit commands after `--` use shared mode.

### Initial agent settings

Add `agent-settings` to a preset to select the agent's initial settings.

```yaml
agents:
  codex:
    command: codex-acp
    agent-settings:
      model: your-model-id
      reasoning_effort: high
      fast-mode: true
```

Use the configuration IDs and values advertised by the agent. Use YAML
strings for choices and `true` or `false` for boolean settings. The available
choices depend on the agent and model. `M-x session-settings` shows the
agent's available settings and choices in the current session.

Mitten applies these settings to each new session created from the preset
over ACP v1 or v2. It applies the model first and uses the updated choices
for the other settings. Unsupported or rejected entries appear in the
conversation. Reopened sessions keep their saved settings.

### System prompt

Add `system_prompt` to append instructions to the agent's system prompt.

```yaml
agents:
  codex:
    command: codex-acp
    system_prompt: |-
      Keep answers concise.
      Explain important trade-offs.
```

Mitten sends the instructions when creating or reopening a session. The agent
must advertise `sessionCapabilities.systemPrompt` when this setting is used.

### Additional workspace roots

Set `additional_directories` to a list of absolute directory paths.

```yaml
agents:
  codex:
    command: codex-acp
    additional_directories:
      - /absolute/path/to/shared-code
      - /absolute/path/to/docs
```

Mitten sends the preset's complete list when creating or reopening a session.
Relative paths still resolve from the session's working directory. The agent
must advertise `sessionCapabilities.additionalDirectories` for a nonempty list.

### MCP servers

Add `mcp_servers` to an agent preset to pass connection details to the agent
when it creates or reopens a session.

```yaml
agents:
  codex:
    command: codex-acp
    mcp_servers:
      - name: local-tools
        command: /absolute/path/to/mcp-server
        args: ["--stdio"]
      - name: remote-tools
        type: http
        url: https://example.test/mcp
```

The default transport is `stdio` and requires an absolute command path. Its
`env` is an optional map. HTTP and SSE require a URL and support an optional
`headers` map. The agent must advertise support for each remote transport used.

## Open and switch buffers

Use `M-x new-session` to start a conversation in the current buffer's
directory. Add a directory to work elsewhere. For example, enter
`M-x new-session ../another project`. Mitten treats the entire argument
as one path and resolves it from the invoking buffer. At the empty welcome
screen it uses the startup directory.

Use `C-x b` or `M-x switch-session` to see open buffers and a separate
list of saved sessions from all directories. Use Up or Down to move
between entries and Enter to switch buffers or load a saved session.
Press `n` for the next page when available.

Open buffers show their activity and questions that need attention.
New sessions appear as `(new session)` until you send a prompt.
`Ready · unseen` marks a turn that finished while another buffer was
selected. Switching to that buffer clears the marker. Each buffer keeps
its draft, queued attachments, scroll position, and unfinished answers.

Use `C-x C-f`, `C-x C-b`, or `M-x sessions` to browse saved sessions.
Tab switches between the invoking directory and all directories. Press
`n` to request the next page or Escape to leave. You can return to the
prompt while a catalog query is pending. Mitten discards replies to
queries you dismissed or replaced. An entry that is already open
selects its buffer. For a saved entry, Mitten uses the reported directory
and asks for it when an all-directory entry omits it.

Questions about the catalog appear in the picker. Unfinished answers
in your conversation are available again when you leave the picker.

From the empty welcome screen, Mitten starts a temporary agent to list
saved sessions. You can answer its questions or choose a sign-in method
in the catalog. Leaving the catalog stops the temporary agent.

Run `M-x status` in a buffer to see its session ID. To reopen it at startup,
run Mitten from the session's working directory with the same agent.

```sh
./build/mitten --resume SESSION_ID codex
./build/mitten --resume SESSION_ID -- codex-acp
./build/mitten --acp-v2 --resume SESSION_ID -- codex-acp
```

On startup, the welcome screen can show up to five recent entries for the
startup directory. The agent must support listing and reopening. When the
prompt is empty, use Up or Down and Enter to open an entry.

ACP v1 uses `session/load` when available and otherwise uses negotiated
`session/resume`. ACP v2 requests full replay and displays the foreground
state the agent reports after replay.

## Close a buffer or remove saved history

Use `C-x k` or `M-x close-session` to close an idle buffer. Confirm if it
has an unsent draft or queued attachments. With remote close support,
the draft is read-only while Mitten waits for the agent to close that buffer.
Mitten detaches the buffer locally when the agent lacks remote close support,
and the shared agent may retain the session. Closing a dedicated buffer
also stops its child. Saved history stays available for reopening when
the agent supports it.

Close a background buffer by highlighting it in the open-buffer picker
and pressing `C-x k`. After closing the active buffer, Mitten selects
the most recently visited remaining buffer. Closing the last buffer
returns to the welcome screen.

To remove saved history, close the corresponding buffer first. If the
agent supports `session/delete`, highlight the saved entry in the catalog,
press `d`, and confirm with `y`. The agent decides how it retains data
after removing the entry from the catalog.

## Restart or reconnect

Use `M-x restart-agent` to reload the configured preset and restart the
child that serves the current buffer. The child must be idle across all
its attached sessions. Mitten keeps the current child running if the
preset cannot be loaded. A launch with an explicit command reuses its
original argument list.

On a shared connection, Mitten reopens the invoking buffer on the new
child and keeps the other buffers readable in their disconnected state.
If a saved session failed to open, restarting that buffer retries its
saved ID and directory. Restarting a buffer whose new session failed
tries to create a new session in that buffer's directory.
Use `M-x reopen-session` inside a disconnected buffer to reconnect it.
The buffer retains its draft and attachments. A successful replay
replaces the transcript. ACP v1 resume without replay keeps the local
transcript. With dedicated connections, restarting a child leaves other
children running.

Use `M-x restart-agent new` to restart and open a fresh buffer. The existing
buffers on the restarted connection remain readable. Changes to
`connection-mode` apply to newly started children. From the empty welcome
screen, either restart command starts a fresh session in the startup
directory using the reloaded preset.

## Session settings

Use `M-x session-settings` or `C-x c` while the agent is idle to see the
settings it provides, such as the model, reasoning level, or operating mode.
Press Enter to open a setting and Enter again to apply the selected value.
After you apply a value, the settings list stays open and shows the agent's
updated values and choices. When you switch models, you can check the new
model's reasoning effort and fast mode here if the agent provides them.
Escape goes back from a setting's choices and closes the settings list.

## Tool details

Use `M-x tools` to browse tool calls in the current conversation. Press Enter to
inspect a call's reported output, file locations, and diffs. Use Page Up and
Page Down to scroll and Escape to return. The permission prompt also shows
any diff the agent supplies for the requested call. A marker identifies a
final line that has no terminating newline.

## Expand conversation details

Thinking, tool calls, terminal activity, and context compaction start folded.
Adjacent thinking messages share a heading such as `Thinking(3)`. The folded
heading previews the latest message. Opening it lists the messages in order.
Tool and terminal headings show the reported command or title and state.
Command headings include the exit code when the agent provides one.

Click a heading marked with `▸` or `▾` to toggle it. To use the keyboard,
press C-x t or run `M-x toggle-details`. Use Up and Down to move between
headings and press Enter or Space to toggle the highlighted heading. Press
Escape to return to the prompt or M-> to follow new output.

Expanded details appear indented below their heading. Tool and terminal previews
show up to 12 wrapped lines, including a marker when earlier lines are omitted.
Use `M-x tools` to inspect the retained output, locations, and diffs.

## Open linked files

Use `M-x links` or `C-x l` to see local file links from the reply at the
current scroll position. Each entry shows the Markdown label, file path, and
line number when present. Use Up or Down to select an entry, Tab to switch
between the reply and the entire conversation, and Enter to open the file.
The list retains the selected entry after the pager exits. Escape returns
to the conversation and its current draft.

Mitten opens files with the `pager` setting, then `$PAGER`, then `less`.
It resolves relative paths from the session's working directory. The list
includes inline Markdown links to local paths and local `file://` URLs.
Links can include a line suffix such as `src/main.cpp:42` or `src/main.cpp#L42`.
With `less`, the display starts at that line.

## Progress and context

While the agent is working, the top of the conversation shows up to two lines
from the start of the latest prompt once the prompt scrolls out of view.
The preview clears when the prompt is visible again or the turn ends.

During a turn, the agent's checklists show how many steps are complete
and which step is in progress. Use `M-x plan` to read checklists and Markdown plans.
The left side of the status line shows a spinner during an active turn, followed
by the model, reasoning effort, and working directory when available. On terminals
with at least 256 colors, separate text colors distinguish the model settings and
working directory on a shared light background. Other terminals use reverse video.
The path uses `~` for the home directory and includes the Git branch in brackets
when the worktree is on a branch. On the right, the agent state precedes `Ctx`
and the last reported context-window percentage, or a dash until the agent
reports usage. `M-x status` shows the token counts and the last reported
cumulative cost for the current session, when available.

Agent notices appear in the conversation with their severity. When an agent
compacts its context, the transcript shows the compaction's progress, summary,
or error in a single entry. Earlier messages remain visible. `M-x status`
also shows the session title and last activity time when the agent supplies them.

## Attach files

When you can send a prompt, type `@` at the start of the prompt or after
whitespace to open the attachment field. It suggests paths relative to the
active session's working directory. Type part of a path to narrow the list,
use Up or Down to select a match, and press Tab to complete it. Completing a
directory adds `/` and shows its contents. Press Enter on a file path to
queue it and return to your draft. Press Escape to cancel or type `@@` to
insert a literal `@` in the draft.

You can also use `M-x attach PATH` to queue a file for the next prompt.
Relative paths are resolved from the active session's working directory.
Enter the path as it appears, including spaces. Use `M-x detach` to clear
the queue.

Files are sent as resource links. When an agent supports image prompts, PNG,
JPEG, GIF, and WebP files are embedded as images. Embedded images may be up
to 4 MiB each. The queue accepts up to 6 MiB of base64 image data in total.
The complete JSON-RPC message, including prompt text, must fit within 8 MiB.

## Insert prompt snippets

Save reusable prompts as `.md` or `.txt` files in `~/.config/mitten/prompts/`.
Mitten uses `$XDG_CONFIG_HOME/mitten/prompts/` when `XDG_CONFIG_HOME` is an
absolute path. The filename without its extension is the snippet name.
A Markdown file takes precedence over a text file with the same name.

Open `M-x snippet` to browse the available snippets, or type a name such as
`M-x snippet review` to find `review.md` or `review.txt`.
A snippet can contain placeholders such as `Review {{file}} for {{concern}}.`
Mitten opens a text field per distinct name. Fill the fields and choose
**Insert into prompt** to place the result at the cursor. Repeated names use
the same value. Names starting with `_`, such as `{{_model}}`, are reserved
and remain in the inserted text. A snippet without placeholders goes straight
into the draft. Both the snippet file and the expanded text are limited to
8 MiB. Press Enter in the prompt editor to send.

## Answer agent questions

When the agent opens a form, use Up or Down to choose a field and Enter to
edit it. Enter toggles a boolean field directly. In a text or choice field,
Enter keeps the edited value, and Escape returns to the review screen.
For integer fields, enter a signed 64-bit integer in decimal notation.
For multiple choices, use Space to toggle a choice and Enter to keep
the selection. Delete clears the selected field.

Review your answers and select **Submit answer** to send them. Select
**Decline** to refuse the request. Press Escape from the review screen or
C-c from anywhere in the form to cancel it.

When the agent asks you to open a URL, review the requesting agent, host, and
full URL. Use Page Up and Page Down to scroll if needed. Press `o` to open
the URL with `open-url-cmnd` or the default browser, `d` to decline, or Escape
to cancel. The agent may report completion after you finish the interaction in
the browser.
The default opener on Debian requires `xdg-open` and a graphical browser session.

## Edit a prompt in an external editor

Press C-x C-e or use `M-x edit-prompt` to open the current draft in your
editor in the buffer's working directory. Paste or edit multiple lines
there, then save and exit to return the text to Mitten. Press Enter to send it. If the editor exits with an
error or the file cannot be read, mitten keeps the original draft.

Mitten uses the `editor` setting, then `VISUAL`, then `EDITOR`, then `vi`.
Use an editor command that waits for editing to finish before it exits.

## Recall a prompt

From the first line of the prompt input, press C-p to recall the most recent
prompt you sent in the current buffer. Press C-p again to go farther back
or C-n to move toward newer prompts. After the newest entry, C-n restores the
draft and cursor position you had before browsing. You can edit a recalled
prompt before submitting it. The history stores prompt text in memory.

Press C-r in the prompt and type to search the same history for a
case-sensitive substring. Press C-r again for an older match. Backspace
changes the query. Press Enter or Tab to put the match in the draft, then
press Enter to send it. Escape, C-g, or C-c cancels the search and restores
the original draft and cursor.

## Keybindings

`C-` means Control. `M-` means Meta, typically Option configured to send Escape.

| Action | Keys |
| --- | --- |
| Send the prompt | Enter |
| Insert a newline in the prompt | C-o, C-j, or Shift-Enter |
| Edit the draft in an external editor | C-x C-e |
| Move the cursor | C-b, C-f, or Left and Right |
| Move by word | M-b, M-f |
| Move by line | Up and Down, or C-p and C-n outside history |
| Recall older or newer prompts | C-p from the first line, then C-p and C-n |
| Search sent prompts | C-r |
| Move to the start or end of a line | C-a, C-e |
| Delete before or after the cursor | C-h, C-d |
| Cut to the end of a line or paste the last cut | C-k, C-y |
| Cut to the start of the current line | C-u |
| Cut the previous or next word | C-w, M-d |
| Redraw the terminal | C-l |
| Scroll the conversation | M-v, C-v, Page Up, Page Down, or mouse wheel |
| Follow new output | M-> or scroll to the end |
| Open the local command palette | M-x |
| Open help | `?` from an empty prompt, or `M-x help` |
| Switch buffers or open a saved session | C-x b |
| Browse saved sessions | C-x C-f or C-x C-b |
| Browse Markdown file links | C-x l |
| Select a conversation heading | C-x t, then Up or Down |
| Toggle the selected heading | Enter or Space |
| Close the current session and keep its history | C-x k |
| Open session settings | C-x c |
| Cycle the agent's session modes | Shift-Tab |
| Open the agent's model picker | M-p |
| Complete the selected local command or first agent slash command | Tab |
| Go back or close the active view | Esc or C-g |
| Cancel the current turn | C-c C-c |
| Exit and stop the agent processes | C-x C-c or `M-x quit` |

Press M-x (typically Alt+x or Option+x) to open the local command palette.
The palette and local help list `help` first, then the remaining commands in alphabetical order.
Type a command name to filter its suggestions. Use Up and Down or C-p and C-n
to select a suggestion, Tab to complete its name, and Enter to run it.
For a command that takes an argument, such as `attach`, press Tab and then
type the argument before pressing Enter. Escape closes the palette
and returns to your draft.

`?` on an empty prompt and `M-x help` open a temporary view with local
commands followed by keybindings. In a nonempty prompt, `?` inserts the
character.
Use the arrow keys or Page Up and Page Down to scroll. Press Tab to switch
between local help and short descriptions of the agent's slash commands.
`M-x agent-commands` opens the agent command list directly. Press Escape
to return to the same conversation and draft.

Shift-Enter inserts a newline when the terminal sends a distinct CSI u or
xterm modified-key sequence, or sends a line feed like C-j. If it sends the
same carriage return as Enter, use C-j or C-o for multiline prompts.
If Enter sends a line feed, configure it to send a carriage return so
mitten can distinguish it from C-j.

C-u, C-w, M-d, and C-k cut text from the prompt. C-y inserts the
most recent cut at the cursor. Word cuts use the same word characters
as M-b and M-f. C-l redraws the active view and keeps the draft and
conversation position.

From the prompt, Shift-Tab cycles the choices in the agent's `mode` setting.
M-p opens the `model` choices directly. Press Enter to apply the selected model
and open the settings list, or Escape to close the picker. Both shortcuts work
while the agent is ready and advertises the corresponding ACP configuration
category. If the agent advertises multiple options in a category, the shortcut
uses the first one. All advertised settings are available with C-x c.
For terminals that send plain Tab for Shift-Tab, bind `cycle-mode` to
another key or use C-x c.

By default, C-g follows Escape in views such as `M-x tools`, `M-x background`,
and session settings. In a detail screen it goes back one level, and in the
list it closes the view. Escape or C-g clears a pending key sequence.
To stop a running turn from the prompt or a tool permission request, press
C-c C-c. The first C-c starts the key sequence and shows a hint. Press C-g
or Escape to leave the agent running. You can also use `M-x cancel`.

Use the command palette for mitten commands. For example, use `M-x quit`
in place of the former `/quit` command. Mitten sends slash commands to the
agent. Type `/` in the prompt to see the agent's advertised commands and
press Tab to complete the first match.

When a permission request opens, read the tool details and the agent's options.
Use Up or Down to choose an option, then press Enter. Page Up and Page Down
scroll long requests. No option is selected when the request opens. Escape or
the default C-g alias clears the selection and keeps the request open. Use
C-c C-c to cancel the turn and its pending permission requests.

The transcript stays in memory while its buffer is open. Tool rows show
the most recent reported status. The status bar shows when the agent is
ready for another prompt and displays stop reasons such as `cancelled`.

### Custom keybindings

Add a `bindings` map to `~/.config/mitten/keybindings.yml` to set shortcuts.
With an absolute `XDG_CONFIG_HOME`, the path is
`$XDG_CONFIG_HOME/mitten/keybindings.yml`.

```yaml
bindings:
  "F2": session-settings
  "F3": escape
  "C-x s": sessions
  "C-x b": ""
```

Existing bindings to `config` are read as `session-settings`.
Entries add or replace shortcuts. An empty string removes a default
shortcut. A shortcut can use a Control or Meta letter (`C-t` or `M-s`),
a function key from `F1` to `F12`, or `Shift-Tab`. A two-key sequence can
also use a printable ASCII key as its second key. Separate the keys with
one space.
C-c can start a two-key sequence. By default, `"C-c C-c": cancel` stops
the current turn from the prompt or a tool permission request.
The `escape` action follows Escape in views that can be dismissed. Its
default binding is `"C-g": escape`. Set `"C-g": ""` to remove that alias.
The built-in cursor movement, newline, turn cancellation, and palette keys
are reserved.
Local commands run from the conversation. Buffer switching, saved session
browsing, and quitting also work during agent questions. Commands that take an argument open the palette with their name
filled in.

The actions `search-history`, `kill-line-start`, `kill-word-backward`,
`kill-word-forward`, `cycle-mode`, and `select-model` apply at the prompt.
`redraw` applies in all views. Custom bindings and chord prefixes take
precedence over the default keys for these actions.

Mitten reads the file at startup. If the file is invalid, mitten uses the
defaults and shows an error above the prompt. `M-x help` lists the active
shortcuts.
