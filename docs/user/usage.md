# Usage

- [Start Mitten](#start-mitten)
- [Work with sessions](#work-with-sessions)
- [Write and send prompts](#write-and-send-prompts)
- [Follow the agent's work](#follow-the-agents-work)
- [Respond to the agent](#respond-to-the-agent)
- [Sign in and recover connections](#sign-in-and-recover-connections)
- [Configuration](configuration.md)
- [Keybindings](keybindings.md)

## Start Mitten

Mitten supports terminals of at least 80 columns by 24 rows. Smaller terminals
may display incorrectly, and Mitten shows no warning.

Mitten requires a foreground terminal. If launched as a background job, it
exits before changing terminal settings or starting the agent.

[Build and install Mitten](../../README.md#build-and-install), then run it from your
project directory. Install your agent's ACP adapter and put it on your `PATH`.
Choose a launch command for your setup.

```sh
mitten -- codex-acp
mitten -- my-agent-acp --agent-option 'argument with spaces'
mitten codex
```

The first two examples pass everything after `--` directly to the agent.
The third uses a named [agent preset](configuration.md#agent-presets).

### Start with a prompt from a file

Use `--prompt-file PATH` to send an initial prompt as soon as the startup
session is ready, then continue in the normal interactive view. Put the
option before the preset or `--`.

```sh
mitten --prompt-file prompt.txt codex
mitten --prompt-file prompt.txt -- codex-acp
mitten --prompt-file <(gh issue view 65) codex
mitten --resume SESSION_ID --prompt-file prompt.txt codex
```

Mitten reads the whole file or pipe before starting the agent and exits
with an error if it cannot. The `<(...)` form is process substitution and
requires a shell that supports it, such as Bash or Zsh. Mitten sends the
text as if you had pressed Enter on it, including
[file mentions](#mention-or-attach-files), and never treats it as a Mitten
command. Empty or whitespace-only input starts Mitten without
sending a prompt. The prompt is recorded in prompt history like a typed
prompt unless you also pass `--no-prompt-history`.

The text appears as the startup session's draft. Until Mitten sends it,
the draft is read-only: you cannot edit, complete, or send it, search
prompt history, or change attachments in that session. Sign-in, permission
and question answers, root review, and switching sessions remain available.
Mitten sends the draft only to the startup session, after any sign-in or
session setup finishes, and you can then edit and send prompts as usual.
If the session cannot start or reopen, the text stays in its draft and
becomes editable. Recover the session, for example with
`M-x reopen-session`, and press Enter to send it. Closing the session
before the prompt is sent asks you to confirm discarding the draft. Mitten
waits for your answer before sending it.

Press Enter to send a prompt and `C-j` or `C-o` to insert a newline. `C-x C-c`
or `M-x quit` exits Mitten and stops its agent processes. If any open session
has a running turn, is still cancelling a turn, or is waiting for a
permission or question answer, Mitten asks for confirmation even if you are
viewing a different session. The confirmation lists those sessions and their
status. Press `y` to quit or `n` or Escape to return to the current view.
Set [`always-confirm-quit`](configuration.md#mitten-settings) to `true`
to ask for confirmation every time.

In shortcuts, `C-` means Control and `M-` means Meta, typically Alt or Option
configured to send Escape.

Press `M-x` to find Mitten commands. Type a name to filter the list, use the
arrow keys or `C-p` and `C-n` to select a command, and press Enter to run it.
For commands with arguments, press Tab to complete the name before typing
the argument. Escape returns to your draft.

Press `?` on an empty prompt or run `M-x help` for commands and active shortcuts.
Help opens in a bordered information view. Tab switches it to the agent's
slash commands. You can also open
that list with `M-x agent-commands`. To enter an agent command, type `/` in
the prompt and press Tab to complete the first match.

### Choose an ACP version

Mitten uses ACP v1 by default. Try the draft ACP v2 protocol with an adapter
that supports it.

```sh
mitten --acp-v2 -- codex-acp
```

`--acp-v2` is short for `--acp-version 2`. Both override the
[configured version](configuration.md#mitten-settings). If the agent
negotiates v1, Mitten restarts it with v1 initialization.

The v2 preview supports streaming replies, session browsing and reopening,
attachments, session settings, plans, usage, tool details, permission requests,
and form and URL questions. It also supports follow-up prompts during a turn,
inspection of reported background work, and additional workspace roots and
system prompts on compatible agents.
Use v1 for Mitten-managed sign-in and preset MCP servers.
See the [agent compatibility matrix](agent-compatibility.md) for tested
adapter versions and features.

## Work with sessions

### Open and switch sessions

Use `M-x new-session` to start a conversation in the current session's
directory or, from the switcher with no open session, in the startup directory. To work in a
different directory, run a command such as `M-x new-session ../another project`.
Mitten treats the entire argument as a path and resolves it from the session
where you ran the command. Use an absolute path or start with `~/` for
a path under your home directory. Leave spaces in names unquoted.

After `new-session` or `new-session-with-options`, type a space to list
Git worktrees and subdirectories. Worktrees show the branch or detached
HEAD status when available. To see worktrees for another repository,
type a directory in it followed by `/`.

Type part of a directory name to narrow the list. Use ↑/↓ or `C-p`/`C-n`
to highlight a candidate and Tab to fill the path. A directory ending in
`/` lists its children. Enter uses the **typed path**, even while the list
is loading. You can enter any accessible directory if Git is unavailable
or worktree discovery fails.

`new-session` starts the session right away with the preset's settings and
shows it while the agent sets it up. To change the model, reasoning effort, or
other agent settings, use [`M-x session-settings`](#session-settings)
once the session is ready, before or after the first prompt.

Press `C-c b` or run `M-x switch-session` to see open sessions and saved
sessions. The switcher lists open sessions under **Open sessions**.
The switcher starts with all directories. Press Tab to restrict saved sessions to
the current directory. Press `C-s` and type to filter by title, working
directory, or session ID. Press `C-s` again while searching to fetch the next
page of saved sessions. Escape or `C-g` leaves search and keeps the selected
session. Use Up and Down to select an entry and Enter to switch or open it.
Each open session keeps its draft, attachments, scroll position, and unfinished
answers. The current draft stays visible below the switcher while the switcher
handles input.

The switcher shows which sessions are working or waiting for an answer. A
spinner marks the start of the row for each visible session processing a turn.
`(new session)` identifies a conversation before its first prompt.
`Ready · unseen` means a turn finished while another session was selected.
Visiting the session clears the marker.

### Set session options

Run `M-x new-session-with-options`, optionally followed by the primary
directory, to choose the working directory, system prompt, and additional
workspace roots before starting a session. The **Working directory** field
starts with the current session's directory, the startup directory, or the
command's argument. Press Enter on it to edit the path with the same
directory and Git worktree candidates as `new-session`: ↑/↓ highlights a
candidate, Tab fills it, and Enter keeps the typed path. Mitten checks the
directory when you leave the field and creates no session until you select
**Submit**. In the session switcher, press
Shift-Enter on a saved session to review its options before opening it. Use
`e` outside the search field, or run `M-x switch-session-with-options` and
select the saved session with Enter. For the current disconnected session,
use `M-x reopen-session-with-options`. Reopening keeps the session's
working directory. These forms do not include agent settings such as the
model. Use `M-x session-settings` after the session opens.

Select **System prompt** to use the preset default, send no system prompt,
or choose a named snippet. Choosing a snippet adds fields for its editable
placeholders. Select **Submit** to open the session. A choice applies to that
operation. When Mitten restarts the connection for an open session, it reuses
the effective prompt held in memory. When explicitly reopening a saved
session, it uses the current preset unless you choose an override. The agent
may keep previously stored instructions when you send no prompt.

`M-x new-session` and Enter on a saved session use the preset system prompt
without opening the options form. If the preset names an unavailable snippet
or the snippet requires an unavailable value, Mitten reports the error before
sending the session request.

#### Additional workspace roots

Repeat `--add-dir PATH` to open a session with several directories, for example
`mitten --add-dir ../shared --add-dir "../design files" codex`. Relative CLI
paths start in the launch directory. Mitten checks each directory, resolves
symlinks, and removes duplicate paths and the primary working directory.
These flags set the complete list for the startup session, including when
used with `--resume ID`. Use `--clear-add-dirs` to supply an empty list.
New sessions use the preset's [default roots](configuration.md#session-setup-options)
when you omit an explicit list.

In the session options form, select a directory row and press Enter to edit
it. Filling the last directory row adds another. Delete clears a row. A
relative **Working directory** starts in the invoking session's working
directory, or the startup directory when no session is open. Relative
additional roots start in the selected working directory and are resolved
when you select **Submit**.

The `new-session-with-roots` and `reopen-session-with-roots` aliases were
removed. Replace custom bindings to them with `new-session-with-options` and
`reopen-session-with-options`.

An open session remembers its roots for reconnects. After restarting Mitten,
saved sessions use roots reported by the agent. If the list is unavailable,
opening from the switcher uses an empty list of roots
unless you review the options. Startup with `--resume` can ask you to confirm
the roots when a compatible agent omits the list. Mitten sends the complete
list when reopening the session. The agent still applies its own access and
permission rules.

### Browse and reopen saved sessions

Press `C-c b` to browse saved sessions grouped by directory. The current
directory comes first, followed by other directories in path order. Sessions
within each group appear in descending update order. The Updated column shows
relative age. On terminals at least 104 columns wide, the detail pane shows
available information about the selected session, including its local update
time. For open sessions, it can also show the first and last prompts from the
local transcript.
Mitten compares normalized paths, including local symlink targets. Sessions with
an unknown working directory appear only in all-directory results. Mitten
asks for the directory when needed to reopen one of those sessions.

Press `C-s` and type to filter by title, working directory, or session ID.
The search ignores case for ASCII letters. Up and Down or `C-p` and `C-n`
select a result. Enter opens the session or switches to it if it is already open.
Tab keeps the query when you switch scopes. Escape or `C-g` clears the
search and returns to the list with the same selected session.

Search covers the pages already loaded. When more pages are available,
press `C-s` again while searching to fetch the next
page. This also works when the loaded pages have no matches. Escape leaves
the list when the search field is closed, including during a request.

If listing requires an answer or sign-in, select **Answer question to list
sessions** or **Sign in to list sessions**, then press Enter. Unfinished
answers in the conversation stay with that session. The switcher reuses an
available connection for the same agent, including from the switcher with no open session.
If it needs a temporary agent process, Mitten stops that process when you
leave the switcher.

Ordinary startup opens the switcher and initializes the agent. Press `n` or
select **New session** and press Enter to start a session with the preset's settings, or
press `e` or Shift-Enter to choose its options first. Agents with
pre-creation settings support receive the preset's
[agent settings](configuration.md#initial-agent-settings) with the creation
request. Other agents receive them once the session exists. Mitten reports
any requested value that the new session omits or changes.
If setup fails while you view the new session, Mitten returns to the previous
view and shows the error.

To find a session's ID, run `M-x status` while viewing that session. Start
Mitten from that session's working directory with the same agent and the ID.

```sh
mitten --resume SESSION_ID codex
mitten --resume SESSION_ID -- codex-acp
mitten --acp-v2 --resume SESSION_ID -- codex-acp
```

### Close a session or remove saved history

Press `C-c k` or run `M-x close-session` to close an idle session. To close
another session, highlight it in the switcher and press `C-d` outside search. Confirm if
the session has an unsent draft or attachments. The switcher stays open for further closes. Mitten locks the draft while
waiting for an agent that supports remote close. Otherwise Mitten detaches
the session locally. Closing a session with a dedicated connection also
stops its agent process.

After closing the active session, Mitten selects the most recently visited
remaining session or returns to the switcher. You can reopen saved
history if the agent supports it.

To remove a saved entry, close the session if it is open. Highlight it in the
saved session list outside search and press `D`. Use Page Up and Page Down
to review a long session ID, then press `y` when the confirmation becomes
available. The agent must support `session/delete` and decides what data to
retain.

### Rename a session

Run `M-x rename-session` to rename the current session. In the switcher,
highlight an open or saved session and press `r` outside search. A saved
session is renamed without opening it. The field starts with the current
title. Press Enter to send the title, or Escape or `C-g` to cancel. Mitten
does not send an empty title.

Renaming works during a turn and leaves the turn and any pending request
running. You can leave the switcher or open the session while the agent
saves the title. Wait for one rename of a session to finish before starting
another or closing the session. If the agent connection ends first, Mitten
reports that the agent may have saved the title. Mitten shows the title the agent saved, which can differ from the
typed text after the agent's normalization. If the agent rejects the title,
the previous title stays and the echo line shows the error. The agent must
advertise `session/set_title` support. It keeps the title and decides
whether automatically generated titles can replace it later.

### Session settings

Press `C-c c` or run `M-x session-settings` to view
options such as model, reasoning effort, and mode. A new session accepts
changes before its first prompt, and the first prompt uses them. Press Enter to open a
setting, then choose a value and press Enter to apply it. The list stays
open with the agent's updated choices. Each current value appears below its
setting name. In the choice list, `(*)` marks the current value and `>` marks
keyboard focus. **Done** has initial focus. Escape
goes back one level. Press `C-g` to leave settings.

You can change settings while the agent is working. The turn continues, and the
agent decides whether the change affects the current work or only later work.
Mitten shows the new value after the agent confirms it. If the agent rejects
the change, the transcript shows the error and the previous value stays. Wait
for one change to finish before making another. If the turn ends first, Mitten
accepts the next prompt once the change finishes.

From the prompt, `C-c m` cycles modes and `C-c p` opens the model picker
when the agent provides the corresponding settings. `M-x cycle-mode` also
cycles modes. [Agent settings shortcuts](keybindings.md#agent-settings-and-execution)

## Write and send prompts

### Edit a draft or recall a prompt

Press `C-x C-e` or run `M-x edit-prompt` to open the draft in an external
editor from the active session's directory. Save and exit to bring the edited
text back, then press Enter to send. Mitten keeps the original draft if the
editor fails or Mitten cannot read the file.

While a separate-window editor is waiting, Mitten displays a frozen frame.
Terminal editors can use the same terminal normally. A job-control stop
returns the terminal to the shell. Terminals without synchronized output
may briefly show the shell during the handoff. Mitten redraws when editing
ends.

[Configure the editor](configuration.md#external-commands).

From the first line of the prompt, press `C-p` to recall the latest prompt
sent in this session. Use `C-p` and `C-n` to move through the in-memory history
and past the newest entry to recover your draft and cursor position.

Press `C-r` to search sent prompts by case-sensitive substring. By default,
the search includes prompts saved from other sessions and previous launches.
Type or use Backspace to edit the query, and press `C-r` again for an older
match. Enter or Tab puts the match in the draft. Escape, `C-g`, or `C-c`
restores the original draft and cursor.

Use `M-x clear-prompt-history` to delete the saved prompt archive and clear
prompt recall in all sessions of the current Mitten process. Archive reads,
writes, and clearing run in the background. The prompt displays a notice if
the operation fails. Prompts sent after requesting a clear remain in history.
[Configure prompt history](configuration.md#prompt-history).

### Mention or attach files

Type `@` at the start of the prompt or after whitespace. Type characters in
the order they appear in a path relative to one of the session's roots.
For example, `tuitr` can find `src/tui_transcript.cpp`. In a Git worktree,
Mitten uses tracked files and unignored untracked files. If Git cannot list
a root, Mitten searches nonhidden paths on disk. Background search shows up
to 100 matches. Mitten marks partial results when indexing reaches its time,
path-count, or size limit. For conventional prefix completion, type a path with a
directory separator, such as `./src/tu` or `../`. Explicit paths can reach
ignored files.

Results in additional roots show their absolute paths. Selecting a result
inserts that path so files with the same name in different roots have
distinct resource links. Relative paths still start in the primary directory.

Use Up or Down to highlight a match. Enter inserts a highlighted file at
the cursor, for example `@"src/main.cpp"`, or opens a highlighted directory
to show its contents. Tab completes the highlighted path in the picker.
To insert a directory reference, type its full path or complete it with Tab,
then press Enter. Escape cancels, and `@@` inserts a literal `@`.

A mention is editable draft text. On submission Mitten resolves each quoted
path and sends its ACP resource link immediately after that mention in the
text. The path stays readable in the prompt, including if it no longer
resolves. File and directory mentions send a URI and name. Relative paths
use the session's working directory.

Use `M-x attach PATH` to supply an explicit attachment at the end of the
prompt. Mitten embeds PNG, JPEG, GIF, or WebP when the agent supports image
prompts and uses resource links for other attachments. Enter paths as written,
including spaces. Use `M-x attachments` to open the current session's queue.
Select a file with Up or Down and press Delete or `d` to remove it. Escape
returns to the draft. `M-x detach` clears the queue. To remove an inline mention,
delete it from the draft.

Embedded images may be up to 4 MiB each, with up to 6 MiB of total base64
image data. The complete JSON-RPC message must fit within 8 MiB.

### Insert prompt snippets

Save reusable prompts as `.md` or `.txt` files under `prompts/` in the
[configuration directory](configuration.md). Use `M-x snippet` to browse them,
or `M-x snippet review` to load `review.md` or `review.txt`. The filename stem
is the snippet name, and Markdown takes precedence for matching names.

For a snippet such as `Review {{file}} for {{concern}}.`, fill in the fields
and select **Insert into prompt**. Repeated placeholders use the same value.
Mitten inserts the result at the cursor. Snippets without editable placeholders
go straight into the draft. The source and expanded text each have an 8 MiB
limit.

Names beginning with `_` are reserved for values Mitten supplies. Unknown or
unavailable built-ins stop expansion and identify the placeholder in the error.

| Placeholder | Value |
| --- | --- |
| `{{_agent_name}}` | Agent's reported name, with the command's executable name as a fallback |
| `{{_model_name}}` | Selected option of the model setting, when known |
| `{{_thought_level}}` | Selected option in the ACP `thought_level` category, when known |
| `{{_preset_name}}` | Active agent preset name, when using a preset |
| `{{_cwd}}` | Session's primary working directory |

The model setting is the first one in the ACP `model` category. If there is
none, it is the setting without a category whose ID is `model`. The settings line
and [`C-c p`](keybindings.md#agent-settings-and-execution) use the same rule.
Model and thought-level values use the selected choice's name when supplied
by the agent, and use its value otherwise. A new session has no reported
model or thought level before setup. Opening saved history has those values
only when reconnecting an existing session that already knows them.

### Follow up or stop a turn

With ACP v2, you can press Enter to send a follow-up while the agent is
working. The agent can insert it immediately or queue it in arrival order.
The echo line counts submissions awaiting an acceptance response.
A prompt appears in the conversation when the agent reports its insertion.

Press `C-c C-c` to stop the current turn from the prompt or a tool permission
request. The first `C-c` shows a hint. Escape or `C-g` clears the pending
shortcut and leaves the turn running. You can also run `M-x cancel` from the
prompt. In v2, this also asks the agent to withdraw pending submissions
that it has yet to insert.

### Schedule a prompt

Run `M-x schedule-prompt` to send a prompt to the current session later,
for example `resume` after an agent's usage limit resets. Enter the time
as `HH:MM` for its next occurrence, or as `YYYY-MM-DD HH:MM`, in the local
time zone. Seconds are optional. The form then shows the resolved date,
and its heading names the target session and directory and the resolved
time with its zone abbreviation, such as `EDT` or `EST`. A date and time
skipped by a daylight saving change is rejected, while an `HH:MM` that
does not exist on the next day moves to the following day on which it
does. A time repeated when the clocks go back means its earliest
occurrence that is still ahead. The Prompt field
accepts several lines: press `C-j` or Shift-Enter for a newline and Enter
to keep the text. The draft and queued attachments in the prompt input are
not changed, and a scheduled prompt carries no attachments.

Each session can have one scheduled prompt. Run `M-x schedule-prompt` again
to review or edit it, `M-x cancel-scheduled-prompt` to cancel it, or
`M-x status` to see when it is due. Closing the session or quitting Mitten
cancels it. Schedules exist only while Mitten is running.

At the scheduled time, Mitten sends the text once through ordinary prompt
submission, even when another session is visible, and stays on the current
view. The echo line names the session when it is not the visible one.
Mitten does not send the prompt, and reports why in that session, when the
agent is working, waits for a permission or question answer, is
disconnected, or the buffer now shows a different conversation. It does
not retry, reconnect, or interrupt a turn. `M-x schedule-prompt` then
offers the unsent text again. A prompt with uncertain delivery follows the
usual [retry rules](#retry-a-prompt-after-a-disconnect). While an external
editor or pager is open, a due prompt is sent when Mitten returns.

## Follow the agent's work

### Progress and context

The header above the prompt shows the working directory, Git branch, and
last reported context-window percentage (for example, `Ctx 32%`). The solid
separator is still when ready and shows a moving highlight while the agent
works. A moving dashed line indicates setup or cancellation. A heavy line
means input is needed. A double line indicates an error, a stopped agent,
a lost connection, or a cancellation timeout. The `›` marks the first
line of the draft, and continuation lines align with its text.

The settings line shows the preset or agent name and the model, reasoning
effort, speed, permission, and mode reported by the agent. An on/off speed
setting appears by name only while it is on, such as `Fast mode`. Narrow
terminals shorten the directory and make room by dropping optional details.

The echo line shows key hints, temporary messages, and diagnostics. Once you
send a prompt, elapsed time appears on the right. It includes tool execution
and permission waits and keeps advancing when you switch sessions. The final
duration stays visible until you start the next turn. ACP v2 follow-ups sent
during a turn share its timer.

Next to the elapsed time, the echo line summarizes the other open sessions:
`! 1 waiting` counts sessions with a pending permission, question, or
sign-in, and `● 2 completed` counts sessions with a finished turn you have
not seen. Both counts appear together as `! 1 waiting · ● 2 completed` when
they fit. If
the line is too narrow, only the waiting count remains, then only the
completed count. Selecting a session clears its completed count. The waiting
count stays until the request is answered.

`C-c i` or `M-x status` shows the active session's details in an
information view. The Session section lists the full title, session
directory, Git branch, agent, session settings such as the model, state,
context usage, cumulative cost, last update, and any scheduled prompt. The
Conversation section previews the first and last prompts in the loaded
transcript, up to three rows each. Copying the view with `w` includes the
full prompts. The Identifiers section lists the session ID and ACP version.
Fields the agent has not reported are omitted. Context usage shows a
percentage only when the agent has reported both the tokens in use and a
nonzero window size. The session directory is the one Mitten configured, not
a directory the agent may use internally.

`M-x quota` shows the usage limits of the agent's account, such as a
5-hour or weekly window, a credit balance, or a spend cap. Each limit shows
the values the agent reports: the percentage used, amounts, the window
length, and the time until it resets. Sessions that share an agent process
share the same quota. Opening the view asks the agent for the latest values.
The agent can also send updates while the view is open. The view says when
the agent does not report quota, and shows how long ago the values arrived.

Information views (status, quota, plan, build information, the unanswered
prompt list, and help) appear in a bordered window at the bottom of the transcript
area. Short content leaves recent conversation visible above the window.
The content updates as the session changes. Scroll with
the arrow keys or Page Up and Page Down, press `w` or `M-w` to copy the full
text, and press Escape or `C-g` to close it. A permission request or agent
question takes precedence while it is pending, and the view returns
after you answer it.

Your messages and the blank lines immediately above and below them use a
contrasting background when the terminal supports 256 colors or more.
If the latest prompt scrolls out of view during a turn,
the conversation shows up to two lines of it until the prompt returns to view
or the turn ends.
Agent checklists show completed steps and the current step. Use `M-x plan`
to read the plan in an information view. Agent notices show their severity, and context compaction
adds a transcript entry while keeping earlier messages visible. The transcript
stays in memory while its session is open.

Agent replies format Markdown headings written with `#`, ordered and
unordered lists, fenced code blocks, and pipe tables as they stream. Table
cells wrap when there is room for columns. Narrow terminals show each cell
on its own labeled line.

### Copy conversation text

Drag over the transcript to select text, then press `M-w` to copy it to the
system clipboard. Release the mouse to finish selecting, and press `C-g` or
Escape to clear the selection. Copying joins lines split by the terminal width.
Use `M-x copy-reply` for the original Markdown of the current reply, including
tables, or `M-x copy-code` for the fenced code block nearest the visible part of
that reply. By default, macOS uses `pbcopy`. On any platform you can set
[`clipboard-command`](configuration.md#mitten-settings) to choose the command.

### Search the conversation

Press `C-s` to start a forward search from the current view, or `C-x C-r` to
start backward. Type a query and use `C-s` or `C-r` to move to the next or
previous match. The search highlights a literal match within a displayed row,
ignores case for ASCII letters, and wraps at the ends of the conversation.
Enter keeps the position. Escape or `C-g` restores the prior scroll position
or resumes following new output if the view was following before the search.

The search covers displayed headings and expanded details, including the
inline tool-output preview. Expand a heading to search its visible body.
New output can supply a match for an active query. If the current match
stays visible in the rendered text, the search keeps it selected.

### Change transcript detail

Press Shift-Tab to cycle the current session's transcript detail through
`collapsed`, `compact`, and `expanded`. The corresponding commands are
`M-x collapse-all-details`, `M-x compact-all-details`, and
`M-x expand-all-details`. Use `M-x cycle-all-details` to cycle from the
command palette. Each session keeps its own level when you switch sessions.
Set the starting level with
[`transcript-detail-level`](configuration.md#mitten-settings).

In collapsed view, thinking, tool calls, terminals, and context compaction
appear as headings. Adjacent thinking messages share a heading that previews
the latest one. Expanded view opens every heading, including new entries.
Tool and terminal headings show an action label such as `Read`, `Edit`, `Call`,
or `Run` in bold text using the terminal's default foreground, followed by
the command or title and its state.
Commands reported as a tool call and a terminal with the same ID show `Call`
on both rows. The exit code appears when available.
The command or title is yellow while running, green on success, and red on
failure. The status text at the end is cyan when colors are enabled.
Monochrome terminals and a nonempty `NO_COLOR` use terminal defaults.

In collapsed or expanded view, click a heading marked `+` or `-` to toggle it.
To use the keyboard, press `C-x t` or run `M-x toggle-details`. Select a
heading with Up or Down and toggle it with Enter or Space. Escape returns
to the prompt. Applying a detail level clears individual heading overrides.
`M->` follows new output.

Compact view keeps conversation messages, pending and running work, and
notices visible. It counts finished calls by action on separate lines for
each outcome.

```text
+ Succeeded - Read(2) Run(1)
  Failed - Run(1)
```

`Cancelled` covers cancelled calls. `Finished` covers terminals that report an
exit without a result. A terminal explicitly referenced by a tool call counts
with that call, and a reported terminal failure can determine its outcome.

Click an activity summary, or select it with `C-x t` and press Enter or Space,
to open that group and see its thinking and tool output. Toggle the `-`
heading to close the group. Use `M-x tools` to inspect retained tool output.

When the transcript ends with thinking, Mitten shows a `+ Thinking(n)` heading
with a preview of the latest thought. Toggle that heading to read the full
thoughts in the group.

### Tool details and background work

Run `M-x tools` and press Enter on a call to inspect its reported output,
file locations, and diffs. Use Page Up and Page Down to scroll and Escape
to go back. Diffs mark a final line that lacks a newline. Expanded tool
and terminal entries in the conversation preview up to 12 wrapped lines.
Use the tool browser for the retained output.

With ACP v2, the status hint shows a count when the agent reports background
work. Run `M-x background` to inspect it. Press `x` on an item if the agent
allows you to stop it. Mitten updates its state from the agent's reports.
V2 terminal output is plain text, with up to 256 KiB retained per terminal.

### Run a launcher

Use `M-x launcher` to list [configured tools](configuration.md#launchers).
Type a prefix and press Tab to complete a name, or select a tool and press
Enter. You can also run a tool directly with `M-x launcher git`,
or [bind it to a shortcut](keybindings.md#custom-keybindings).

The tool starts in the current session's primary working directory, including
when the session uses a Git worktree. Launchers leave your draft intact.
They run locally without requesting agent permission or sending commands,
output, or errors to the agent. Failures appear in the local status line.

### Open links

Press `C-x l` or run `M-x links` to browse Markdown links and images from the reply
at the current scroll position. If that reply has no links, the picker opens
on the whole conversation instead. Tab switches between that reply and the
whole conversation. Links in replies are underlined and colored, and unsupported
targets and code are left plain. Use Up or Down to select a link, then Enter to open it.
The picker keeps the selection when the opener exits. Escape returns to
the conversation and draft.

HTTP and HTTPS links, including remote images, use the URL opener. Relative
paths resolve from the session's working directory. Local links may use
local `file://` URLs or paths such as `src/main.cpp:42` and `src/main.cpp#L42`.
With `less`, Mitten opens the file at the specified line. Directories and
configured file types can open in external applications.
[Configure external commands](configuration.md#external-commands).

## Respond to the agent

Session permission requests and questions appear below the transcript in place
of the prompt, in a frame titled with the request type and
`Waiting for your response`. The draft,
cursor, and queued attachments return after the interaction. Switch sessions as usual to answer another session's request.
Use `M-p`, `M-v`, `C-v`, or the mouse wheel over the transcript to scroll it
independently. Use Page Up and Page Down to scroll the interaction.

You can change how the transcript shows details before you answer. Shift-Tab
cycles the detail level, except in forms, where it moves to the previous
field. `M-x` offers `cycle-all-details`, `expand-all-details`,
`collapse-all-details`, and `compact-all-details` beside the recovery
commands. Click a heading in the transcript to expand or collapse it. These
changes keep the request, its selection, and the values you entered.

### Tool permission requests

Read the request and any command arguments, working directory, paths,
or diff the agent provides. Mitten lists additional input fields with their
values. Press `d` to expand the review and see the complete raw input when
available. Press `d` again to return to the summary.

Use Up or Down to choose one of the agent's options. Approval requires
viewing the entire request. Wait for the highlighted option to appear
before pressing Enter. For a tall option, scroll through all of its
highlighted lines while it is selected and confirm with part of the
highlight still visible. Changing the detail view, resizing, or switching
sessions restarts the review. Enlarge the terminal if the request cannot fit.

Escape or `C-g` dismisses a visible v2 request. In v1, these keys clear the
selection and keep the request open. `C-c C-c` requests cancellation of the
foreground turn. In v2, the agent withdraws the requests that belong to
the cancelled work. Pending background requests can remain.

Commands, working directories, and paths appear in quotes. A tab appears
as `\t` and a literal backslash as `\\`. Command line breaks appear
as `\n` followed by a new display line. Diffs show the affected path and
change counts when available. `+` and `-` mark changes, and Git patch
hunk ranges provide source line numbers when the terminal has room.

### Answer a form or open a URL

Type directly into the focused text or numeric field. The usual Emacs
editing keys work here. Enter integers as signed 64-bit decimal numbers.

The form lists every field with its question, its choices or current value,
and a `1/4` counter, so its height does not change as you move. The focused
field is marked with `>` and shown in bold. Answers you have already given
stay visible.

Use Tab or Shift-Tab to move between fields and actions. In a choice list,
Up and Down or `C-p` and `C-n` move through the choices and continue to the
previous or next field at either end. In other fields, Up and Down or `C-p`
and `C-n` move between fields. Enter keeps focus in the current field and
validates text or numeric input. Moving selects a single-choice value. Space
(or the ideographic space your input method sends) selects the focused single
choice and moves to the next question. It toggles the focused multiple choice
or a boolean without moving. Clear a text field by erasing its contents. Use
Delete to clear a boolean or choice field.

Text and numeric fields stay on one line. Focus a field to edit its full
value when the preview is shortened. Press Enter once **Submit answer** or
**Decline** is visible and highlighted to respond. Escape or `C-c` cancels
the form.

For a URL request, review the agent name, host, and full URL. Use Page Up and
Page Down to show every row of the review. Press `o` when the hint says
`o open in browser`. Resizing restarts the review. Press `d`
to decline or Escape to cancel. The agent may report completion after you
finish in the browser. The default on Debian requires `xdg-open` and a
graphical browser session. [Configure the opener](configuration.md#external-commands).

### Review interaction history

Entries for permission requests and agent questions stay at their original
position in the live transcript and show the outcome. Expand an entry like a
tool detail to review the request and its selected option or submitted values. Permission
outcomes describe the authorization decision. Tool entries show execution
results. Sensitive form fields appear redacted, and URL entries retain the
host. A new or replaced transcript depends on what the agent replays.

## Sign in and recover connections

### Sign in or out

Use `M-x auth` to list the agent's ACP v1 sign-in methods and `M-x auth ID`
to select one. If it offers none, sign in with the agent directly and run
`M-x restart-agent`.

For terminal sign-in, review the arguments and environment overrides. Use
Page Down to reach the end of a long review, then press `y` to run sign-in
in the terminal. Escape cancels. Use an agent executable or script directly.
Common shell and remote-command wrappers disable terminal sign-in.

After successful terminal sign-in, Mitten reconnects and retries pending
session creation or reopening. For an already open session, Mitten reopens
it when supported and starts a new session otherwise.

Run `M-x logout` if the agent supports sign-out. Both logout and terminal
sign-in require every session on that connection to be idle and free of
pending questions. Other dedicated connections can keep working. The agent
decides whether its open sessions stay usable after logout. Sign in again
with `M-x auth ID`. Mitten retries any new or reopened session that was
waiting for sign-in. You can repeat other operations after signing in.

### Restart or reconnect

Use `M-x reopen-session` in a disconnected session to keep its draft and
attachments while reconnecting. A successful replay replaces the transcript.
When Mitten reopens an ACP v1 session with `session/resume` and the agent
sends no replay, Mitten keeps the local transcript.

If Mitten cannot send a required reply such as a permission answer, every
session on that connection disconnects. Reopening lets the agent request
any approvals it still needs.

To restart the agent process for the current session, run `M-x restart-agent`.
All sessions on that process must be idle unless a signal has stopped the
process. If a signal stops the process, Mitten shows the signal and keeps the
connection open.
The restart command can replace a stopped process even during a pending turn.
Mitten reloads the preset or reuses the original explicit arguments. If the
preset fails to load, the existing process keeps running.

On a shared connection, Mitten reopens the session where you ran the command
and leaves the others readable and disconnected. On a dedicated connection,
other agent processes keep running. Restarting a session that failed to open
retries the saved session or creates the requested new session in its original
directory.

Run `M-x restart-agent new` to restart into a new session and keep the
previous sessions readable. Changes to `connection-mode` apply to newly
started agent processes. From the empty switcher, either restart
command starts a fresh session in the startup directory.

Mitten waits up to 30 seconds for control replies such as initialization,
listing and closing, and up to 2 minutes for session creation, reopening and
authentication. A timed-out list request or settings change can be retried on
the same connection. The agent may still have applied the settings change.
Other control timeouts disconnect the affected connection. Regular prompts
can run indefinitely. If cancellation is still pending after 10 seconds,
Mitten shows a recovery message.

Use `M-x restart-agent force` to recover a running, cancelling, or otherwise
unresponsive connection. Mitten lists the affected sessions before asking
you to confirm with `y`. Use `M-x restart-agent force new` to start a new
session. Each session keeps its unsent drafts and attachments. Use
`M-x reopen-session` to reopen other sessions on the shared connection.

### Retry a prompt after a disconnect

After reopening the original session, run `M-x retry-prompt` to review
submissions with uncertain delivery, then `M-x retry-prompt NUMBER` to
resend one. Mitten keeps unanswered prompts in memory for the current
process. It resends the original prompt blocks and, in ACP v2, reuses the
idempotency key. The agent may run a resent prompt again.

### Check the build and protocol log

Run `mitten --build-info` or `M-x build-info` to see the version, Git revision
and branch, build type, and compiler. A clean checkout at the `v<version>` release tag uses the plain version.
Other revisions add `-dev`, including when the tag is missing or unreachable.
With no usable Git metadata, the version ends in `-unknown`.

When the matching release tag is reachable, the `Revision` field shows the
tag, commit distance, and abbreviated hash, for example
`v1.0.0-12-g362de11bc785`. If the tag is missing or unreachable, the field
shows the abbreviated hash alone. With no usable Git metadata, it shows
`unknown`. Tracked changes in the index or working tree add `-dirty` to both
the version and revision.

Run `M-x debug-info` for a read-only snapshot of the current session and agent
connection. It opens in a borderless view that takes precedence over agent
questions and permission reviews. The snapshot shows build identifiers,
uptime, peak memory, session states, pending RPCs, queue counts, and the
current transcript layout. Scroll with the arrow keys or Page Up and Page
Down, and close with Escape. Run the command again to take a fresh snapshot.
The view marks manager or transport data as unavailable when it cannot be
read immediately.

The snapshot shows local numeric handles and fixed state names. It excludes
working paths, prompt and tool text, credentials, agent-assigned IDs, and
protocol payloads.

Run `M-x start-event-trace` before reproducing a problem. Mitten records
the latest 512 internal events in memory. Run `M-x stop-event-trace` to stop
collecting while keeping the recent events. Use `M-x dump-event-trace trace.tsv`
to save a copy, with the path resolved from the active working directory.
Export creates a new owner-only file. Use a fresh filename for each export.

The trace contains relative timestamps, local handles, RPC method names
from a fixed list, and state transitions. Compare sequence numbers and
connection generations when following a request through the trace. An
overwritten or dropped count indicates that some events are missing. The
trace starts disabled on each launch and contains events recorded while
it was enabled.

For ACP traffic, pass `--protocol-log=FILE` before the preset name or `--`.

```sh
mitten --protocol-log=acp.jsonl -- codex-acp
```

The log contains JSON Lines records for complete ACP frames. Use `generation`
to select an agent process and `direction` to select sends or receives.
Generation numbers are unique within one Mitten launch. See the
[protocol log format](../technical/diagnostics.md#protocol-log) for field definitions.

```sh
jq -c 'select(.direction == "send" and .generation == 1 and .message.method? == "initialize")' acp.jsonl
jq -c '.message' acp.jsonl
```

Move or remove any legacy text-format log before reusing its path so both
formats stay in separate files. Mitten creates new logs with owner-only
permissions. To append to an existing JSON Lines log, use a file you own
with owner-only permissions (`chmod 600 FILE`). On macOS, the file must
also have no extended access control list. Use `chmod -N FILE` to remove
the list from a dedicated log file. An unsafe log path prevents the agent
connection from starting.

Raw frames can contain prompts, file contents, and credentials. Log files
grow with traffic. Use a fresh filename per run, or archive and remove the
log after Mitten exits.
