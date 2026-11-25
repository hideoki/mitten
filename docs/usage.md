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

To try a new text conversation using the ACP v2 preview, start an agent that
supports v2 with this option.

```sh
./build/mitten --acp-v2 -- codex-acp
```

Mitten uses ACP v1 by default. If the agent selects v1 during negotiation,
Mitten restarts it with the full v1 initialization. The v2 preview supports
new sessions, text streaming and foreground cancellation. Use v1 for session
reopening, attachments, preset session options, sign-in and tool interactions.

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

Use `M-x logout` while the agent is idle if it supports ACP sign-out. The
agent decides whether its open sessions remain usable after signing out.
Use `M-x auth ID` to sign in again. Mitten retries a new or reopened session
that was waiting for sign-in. You can repeat other operations after signing in.

## Agent presets

Save presets in `~/.config/mitten/config.yaml`. If `XDG_CONFIG_HOME` is an
absolute path, use `$XDG_CONFIG_HOME/mitten/config.yaml`.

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

mitten looks for `config.yaml`, `config.yml`, and `config.json` in that order and
reads the first file it finds. All three use the same fields.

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

## Restart the agent

Use `M-x restart-agent` while the agent is idle, disconnected, or waiting
for authentication. The command is also available after you close a session.
Mitten reloads the preset, restarts the agent, and reopens the session with
the updated MCP configuration. If mitten cannot load the preset, it keeps
the current agent running. If you launched with an explicit command, mitten
starts that command again with the same arguments.

Reopening requires `session/load` or `session/resume`. With `session/load`,
the agent replays the transcript. With `session/resume`, mitten keeps the
transcript already on screen. If the current agent is idle and does not
support either method, mitten keeps it running.

If reopening fails, use the error message to diagnose the failure and retry
`M-x restart-agent`. Use `M-x restart-agent new` to restart the agent and start
a new conversation. Mitten clears the previous transcript and queued
attachments when the new session opens. If there is no session to reopen,
`M-x restart-agent` also starts a new conversation.

## Resume a session

Use `M-x sessions` while the agent is idle to browse conversations for the current
directory. Use Up or Down to select a conversation and Enter to reopen it. Press
Tab to switch between the current directory and all directories, `n` to fetch
the next page when available, or Escape to leave the list.

Run `M-x status` in an open conversation to see its session ID. To resume it,
start mitten from the session's working directory and use the same agent.

```sh
./build/mitten --resume SESSION_ID codex
./build/mitten --resume SESSION_ID -- codex-acp
```

Browsing requires the agent's session-list capability. Both ways of reopening
a session use `session/load` when the agent advertises `loadSession`, so the
transcript includes earlier messages. If the agent only advertises
`sessionCapabilities.resume`, mitten uses `session/resume` and the transcript
starts with new messages while the agent retains the conversation context.
A successful switch replaces the transcript and clears queued attachments. If
the switch fails, the current conversation and queued attachments stay
available. While creating or reopening a session, mitten buffers up to
65,536 updates and 64 MiB of session IDs and update payloads.
Exceeding either limit fails the operation.

## Start, close, or remove a session

Use `M-x new-session` while the agent is idle, including after closing a
session. The new conversation uses the current session directory and the same
agent and MCP configuration. After creation succeeds, Mitten switches the
transcript to the new conversation. The previous session remains available
through the agent's session list when supported.

If the agent supports `session/close`, use `M-x close-session` while the
agent is idle to close the active session and release its resources. If the
agent supports reopening, use `--resume` to reopen the saved conversation.
If it also supports listing, you can select the session in `M-x sessions`.

If the agent supports `session/delete`, highlight a saved session in
`M-x sessions` and press `d`. Check the title, session ID, and directory.
Press `y` to remove the session from the list, or press `n` or Escape to keep
it. The agent may keep the conversation data after removing the session
from the list. If you remove the active session, mitten clears the
conversation view.

## Session settings

Use `M-x config` while the agent is idle to see the settings it provides, such
as the model, reasoning level, or operating mode. Press Enter to open a
setting and Enter again to apply the selected value. Escape goes back.

## Tool details

Use `M-x tools` to browse tool calls in the current conversation. Press Enter to
inspect a call's reported output, file locations, and diffs. Use Page Up and
Page Down to scroll and Escape to return. The permission prompt also shows
any diff the agent supplies for the requested call. A marker identifies a
final line that has no terminating newline.

## Progress and context

During a turn, the agent's checklists show how many steps are complete
and which step is in progress. Use `M-x plan` to read checklists and Markdown plans.
The status line below the prompt shows the working directory, agent state,
and the current model and reasoning effort when the agent reports them
as session settings. A spinner indicates an active turn. The status
line also shows `Ctx` and the last reported context-window percentage, or a dash until the
agent reports usage. `M-x status` shows the token counts and the last reported
cumulative cost for the current session, when available.

Agent notices appear in the conversation with their severity. When an agent
compacts its context, the transcript shows the compaction's progress, summary,
or error in a single entry. Earlier messages remain visible. `M-x status`
also shows the session title and last activity time when the agent supplies them.

## Attach files

Use `M-x attach PATH` to queue a file for the next prompt. Relative paths are
resolved from the active session's working directory. Enter the path as it
appears, including spaces. Use `M-x detach` to clear the queue.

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
**Decline** to refuse the request, or press Escape from the review screen or
C-g from anywhere in the form to cancel it.

When the agent asks you to open a URL, review the requesting agent, host, and
full URL. Use Page Up and Page Down to scroll if needed. Press `o` to open
the URL in your default browser, `d` to decline, or Escape to cancel. The
agent may report completion after you finish the interaction in the browser.
On Debian, opening a URL requires `xdg-open` and a graphical browser session.

## Edit a prompt in an external editor

Press C-x C-e or use `M-x edit-prompt` to open the current draft in your
editor. Paste or edit multiple lines there, then save and exit to return
the text to mitten. Press Enter to send it. If the editor exits with an
error or the file cannot be read, mitten keeps the original draft.

Mitten uses `VISUAL`, then `EDITOR`, then `vi`. The editor command can
include arguments. Use an editor command that waits for editing to finish
before it exits.

## Keybindings

`C-` means Control. `M-` means Meta, typically Option configured to send Escape.

| Action | Keys |
| --- | --- |
| Send the prompt | Enter |
| Insert a newline | C-o |
| Edit the draft in an external editor | C-x C-e |
| Move the cursor | C-b, C-f, or Left and Right |
| Move by word | M-b, M-f |
| Move by line | C-p, C-n, or Up and Down |
| Move to the start or end of a line | C-a, C-e |
| Delete before or after the cursor | C-h, C-d |
| Cut to the end of a line or paste the last cut | C-k, C-y |
| Scroll the conversation | M-v, C-v, Page Up, Page Down, or mouse wheel |
| Follow new output | M-> or scroll to the end |
| Open the local command palette | M-x |
| Browse saved sessions | C-x b or C-x C-b |
| Close the current session and keep its history | C-x k |
| Open session settings | C-x c |
| Complete the selected local command or first agent slash command | Tab |
| Cancel the current turn | C-g or C-c |
| Exit and stop the agent | C-x C-c or `M-x quit` |

Press M-x (typically Alt+x or Option+x) to open the local command palette.
Type a command name to filter its suggestions. Use Up and Down or C-p and C-n
to select a suggestion, Tab to complete its name, and Enter to run it.
For a command that takes an argument, such as `attach`, press Tab and then
type the argument before pressing Enter. Escape or C-g closes the palette
and returns to your draft.

`M-x help` opens a temporary view with local commands followed by keybindings.
Use the arrow keys or Page Up and Page Down to scroll. Press Tab to switch
between local help and short descriptions of the agent's slash commands.
`M-x agent-commands` opens the agent command list directly. Press Escape or
C-g to return to the same conversation and draft.

C-g and C-c act on the active view. In the prompt editor or permission
view they cancel the turn. In help, the command palette, the session browser,
the settings browser, or a form they close the view or cancel the form.
Escape or C-g clears a pending key sequence.

Use the command palette for mitten commands. For example, use `M-x quit`
in place of the former `/quit` command. Mitten sends slash commands to the
agent. Type `/` in the prompt to see the agent's advertised commands and
press Tab to complete the first match.

When a permission request opens, read the tool details and the agent's options.
Use Up or Down to choose an option, then press Enter. Page Up and Page Down
scroll long requests. No option is selected when the request opens. C-g cancels
the turn and any pending permission requests.

The transcript stays in memory until you switch conversations or exit. Tool rows
show the most recent reported status. The status bar shows when the agent is
ready for another prompt and displays stop reasons such as `cancelled`.

### Vi prompt editing

Set `prompt_mode: vi` in `~/.config/mitten/keybindings.yml` to enable vi
editing at startup. With an absolute `XDG_CONFIG_HOME`, use
`$XDG_CONFIG_HOME/mitten/keybindings.yml`. Keep any existing `bindings` map
alongside this setting.

```yaml
prompt_mode: vi
```

Use `prompt_mode: emacs` to select the default Emacs bindings. The `--vi`
flag enables vi editing for the current launch regardless of the setting.
The prompt starts in Insert mode. Press Escape to switch to Normal mode.
The prompt hint shows the current mode.

| Normal mode action | Keys |
| --- | --- |
| Move by character or line | h, j, k, l or arrow keys |
| Move by word or to a line boundary | w, b, 0, $ |
| Insert at or after the cursor | i, a |
| Insert at the start or end of a line | I, A |
| Open a line below or above | o, O |
| Delete a character, to end of line, or a whole line | x, D, dd |
| Yank a whole line | yy |
| Delete or yank with a motion | d or y followed by h, l, w, b, 0, or $ |
| Paste after or before the cursor or line | p, P |

Enter sends the prompt in either mode and returns to Insert mode on success.
In Normal mode, `:` opens local commands. For example, `:sessions` opens
saved sessions, `:help` opens help, and `:q` exits. Type the command and press
Enter. The command field accepts text and supports Tab completion and Escape
to close.

Use `C-u` / `C-d` to scroll the transcript by half a page, `C-b` / `C-f` by
a page, or `C-y` / `C-e` by one line. Use `gg` to jump to the beginning and
`G` to follow the latest output. `j` / `k` move within the draft.

In session and settings lists, tool views, help, and agent dialogs, use
`j` / `k` to move the selection or scroll. `C-b` / `C-f` act like Page Up
and Page Down. Text fields accept regular typing.

### Custom keybindings

Add a `bindings` map to `~/.config/mitten/keybindings.yml` to bind keys to
local commands. With an absolute `XDG_CONFIG_HOME`, the path is
`$XDG_CONFIG_HOME/mitten/keybindings.yml`.

```yaml
bindings:
  "F2": config
  "C-x s": sessions
  "C-x b": ""
```

Entries add or replace shortcuts. An empty string removes a default
shortcut. A shortcut can use a Control or Meta letter (`C-t` or `M-s`), or
a function key from `F1` to `F12`. A two-key sequence can also use a
printable ASCII key as its second key. Separate the keys with one space.
Prompt editing, cancellation and the command palette keep their built-in
keys. Shortcuts run from the conversation, and the shortcut for `quit`
also works in other views. Commands that take an argument open the palette
with their name filled in.

Mitten reads the file at startup. If the file is invalid, mitten uses the
defaults and shows an error above the prompt. `M-x help` lists the active
shortcuts.
