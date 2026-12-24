# Configuration

Mitten reads its configuration from `~/.config/mitten/`, or from
`$XDG_CONFIG_HOME/mitten/` when `XDG_CONFIG_HOME` is an absolute path.
This directory also holds `keybindings.yml` and the `prompts/` directory.
[Usage guide](usage.md) · [Keybindings](keybindings.md#custom-keybindings) ·
[Prompt snippets](usage.md#insert-prompt-snippets)

## Mitten settings

Mitten creates `config.yml` at startup if it is missing. The new file
contains `spinner-type: braille`. Restart Mitten to apply these settings.
If the file fails validation, Mitten reports the error and uses built-in
application settings before applying command-line overrides.

| Setting | Values |
| --- | --- |
| `spinner-type` | Spinner in the session switcher. Use `braille` (default), `line` (ASCII), or `circle` (rotating half-filled circles). |
| `acp-version` | `1` (default) or `2` (preview). `--acp-version 1`, `--acp-version 2`, or `--acp-v2` overrides the file for a single launch. |
| `transcript-detail-level` | Initial display for each session. Use `collapsed` (default), `compact`, or `expanded`. See [Change transcript detail](usage.md#change-transcript-detail). |
| `prompt-history` | `true` (default) saves sent prompt text across launches. `false` keeps prompt recall in memory. |
| `always-confirm-quit` | `true` asks for confirmation every time you run `quit`. `false` (default) asks only when an open session has unfinished work. |
| `editing-mode` | `emacs` (default) or `vi`. `--vi` selects vi for a single launch. See [Vi mode](keybindings.md#vi-mode). |
| `launchers` | Named local tools for [M-x launcher](#launchers). |
| `editor`, `pager`, `open-url-cmnd`, `file-openers`, `directory-opener` | Executables for editing drafts and opening links. See [External commands](#external-commands). |
| `clipboard-command` | Executable or argument list that reads transcript text on standard input. The default on macOS is `/usr/bin/pbcopy`. On Wayland, for example, set `clipboard-command: [wl-copy]`. |

### Prompt history

Mitten saves prompt text in `~/.local/state/mitten/prompt-history.json`, or
`$XDG_STATE_HOME/mitten/prompt-history.json` when `XDG_STATE_HOME` is absolute.
The archive keeps up to 500 prompts and 256 KiB of prompt text. Prompts over
32 KiB stay available through in-memory recall in their session. Mitten creates
the history directory and files with owner-only permissions.

For sensitive prompts, launch with `--no-prompt-history` or set
`prompt-history: false` in `config.yml`. Use `M-x clear-prompt-history`
to delete an existing archive.

### External commands

Use a string for an executable without arguments or a list containing the
executable and each argument. Mitten appends the file path or URL as the
final argument.

```yaml
editor: [code, --wait]
pager: [less, -R]
open-url-cmnd: open
file-openers:
  - extensions: [png, jpg, jpeg, gif, svg, webp, pdf]
    command: [open, -a, Preview]
  - extensions: [html, htm]
    command: [open, -a, Safari]
directory-opener:
  command: open
```

| Setting | Fallback |
| --- | --- |
| `editor` | `$VISUAL`, then `$EDITOR`, then `vi`. Use an editor command that waits for editing to finish. |
| `pager` | `$PAGER`, then `less`. |
| `open-url-cmnd` | `open` on macOS or `xdg-open` on Debian. Used for HTTP/HTTPS links and URL requests. |
| `file-openers` | The pager opens files without a matching extension rule. |
| `directory-opener` | `open` on macOS or `xdg-open` on Debian. |

File rules match the linked filename's last extension without regard to ASCII
case. A leading dot is optional, and each extension can appear once. Regular
file links to a particular line always use the pager. Mitten resolves the path
and passes it as one absolute argument to the configured command.

URL, file, and directory openers run in the background by default. Set `terminal: true`
on a file rule or directory opener that needs the foreground terminal.
The picker launches an opener when you press Enter.

### Launchers

Define local tools under `launchers` in `config.yml`. Each name must be nonempty
and contain no spaces or ASCII control characters.

```yaml
launchers:
  git:
    command: [tmux, new-window, -c, "{{_cwd}}", lazygit]
  files:
    command: yazi
    terminal: true
```

Use a literal executable name or a list starting with the executable.
Arguments can include [built-in placeholders](usage.md#insert-prompt-snippets).
Mitten expands each argument separately, without shell evaluation, word
splitting, or an extra path argument. Unknown, editable, or unavailable
placeholders prevent the command from starting.

By default the command runs in the background with standard input, output,
and error redirected to `/dev/null`. Set `terminal: true` to use Mitten's
terminal until the tool exits. See [Run a launcher](usage.md#run-a-launcher).

## Agent presets

Add named presets under `agents` in `config.yml`. Only `command` is required.
Each item in `args` becomes one argument, and `env` overrides values in the
agent process's environment.

```yaml
agents:
  codex:
    command: codex-acp
    env:
      NO_BROWSER: "1"
```

Run `mitten codex` to launch this preset. Mitten looks for presets in
`config.yaml`, `config.yml`, and `config.json`, in that order. It uses the
first file it finds, skipping `config.yml` if it contains only Mitten
settings. A parse error or a missing preset in the selected file stops lookup.

### Connection mode

With `connection-mode: shared` (the default), open sessions use the same
agent process and the agent decides whether turns can run concurrently.
An explicit command after `--` also uses shared mode.

```yaml
agents:
  isolated:
    command: my-agent-acp
    connection-mode: per-session
```

With `per-session`, each session has its own agent process. Each process
initializes independently and may require sign-in. To open saved history,
the agent must support reopening it from a fresh process.

### Initial agent settings

Use `agent-settings` to select values for new ACP v1 or v2 sessions.
Choose the IDs and values the agent advertises in `M-x session-settings`.
Use YAML strings for choices and `true` or `false` for boolean settings.

```yaml
agents:
  codex:
    command: codex-acp
    agent-settings:
      model: your-model-id
      reasoning_effort: high
      fast-mode: true
```

Mitten sets the model first, then uses the updated choices for other settings.
Unsupported or rejected entries appear in the conversation. Reopened sessions
keep their saved settings.

### Session setup options

You can set these preset options independently. Both ACP versions support
system prompts and additional workspace roots when the agent advertises the
corresponding capabilities. Use `mcp_servers` with ACP v1. With ACP v2,
session setup fails if the preset contains any MCP servers.

```yaml
agents:
  my-agent:
    command: my-agent-acp
    system_prompt: |-
      Keep answers concise.
      Explain important trade-offs.
    additional_directories:
      - /absolute/path/to/shared-code
    mcp_servers:
      - name: local-tools
        command: /absolute/path/to/mcp-server
        args: ["--stdio"]
      - name: remote-tools
        type: http
        url: https://example.test/mcp
```

- `system_prompt` appends literal instructions to the agent's system prompt.
  To use a snippet instead, set `system_prompt_snippet: review` and put
  `review.md` or `review.txt` in the configuration directory's `prompts/`
  subdirectory. Configure one of these keys per preset. The snippet expands
  automatically on session creation and explicit reopening. It must resolve
  every placeholder using the context available before the session opens.
  These options require `sessionCapabilities.systemPrompt` in ACP v1 or
  `session.systemPrompt` in the ACP v2 preview.
  [Session options](usage.md#set-session-options) · [Snippet placeholders](usage.md#insert-prompt-snippets).
- `additional_directories` supplies default absolute paths for new sessions.
  An explicit session list replaces these defaults. To use a nonempty list,
  the agent must advertise `sessionCapabilities.additionalDirectories` in
  ACP v1 or `session.additionalDirectories` in the ACP v2 preview.
  [Set workspace roots for a session](usage.md#additional-workspace-roots).
- `mcp_servers` passes MCP connection details to the agent. The default
  transport, `stdio`, requires an absolute command path and accepts `args`
  and an `env` map. For `http` or `sse`, use an HTTP(S) URL and an optional
  `headers` map. The agent must advertise each remote transport you use.
