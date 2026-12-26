# Interactive TUI checks

`tools/tui_check.py` runs a built Mitten in a local PTY. It starts a scripted
ACP agent and keeps the same process running while reading commands from
stdin. The working directory, home, and XDG configuration and state are
temporary. The scenarios use local fixtures and need no credentials or
network access.

## Setup

Run from the repository root on macOS or Linux with a working PTY. Reuse an
existing build directory if it is configured for this checkout. See the
[build instructions](../../README.md#build-and-install) for initial setup.

```sh
python3 -m venv .venv
.venv/bin/python -m pip install -r tests/requirements.txt
tools/verify.sh build build --target mitten
```

[pyte](https://pypi.org/project/pyte/0.8.2/), pinned with its dependency in
the [test requirements](../../tests/requirements.txt), is needed by the screen
tool and by the PTY tests that use screen assertions. Mitten itself does not
use it. To register those tests, configure the build with the same
interpreter, as shown [below](#run-the-focused-checks).

The tool shares its PTY lifecycle, screen decoding, waits, named keys, and
failure diagnostics with the automated PTY tests. See
[screen and raw-byte assertions](test-strategy.md#screen-and-raw-byte-assertions)
for the shared API.

## Run an interaction

For an interactive session, run the first line without the heredoc and
enter commands one at a time. For a repeatable check, pipe commands as shown.
The tool creates a fixture session with its default settings and waits for a full redraw with the ready separator in the prompt header
before reading commands.

```sh
.venv/bin/python tools/tui_check.py build/mitten --scenario permission <<'EOF'
send Review the operation
key enter
wait Review fixture operation
screen
key down
wait-highlight Allow once
key down
wait-highlight Reject once
screen
key enter
wait Fixture permission: reject
screen
stop
EOF
```

`screen` writes one visible frame as plain text. It preserves the screen's
rows, indentation, and internal spaces, and trims trailing spaces on each row.
For color or focus checks, use `cursor` and `cell ROW COLUMN` for JSON output
with one-based coordinates. Use `wait-highlight TEXT` when the target label
changes to reverse video. Use `wait TEXT` with a marker that first appears
after the action when possible. Both commands match the current visible
screen. Input and rendering are asynchronous, so use a wait before taking
a screen that depends on a key or text input.

`key` accepts common names such as `enter`, `tab`, `shift-tab`, `down`,
`page-down`, and `esc`, plus individual characters and Emacs-style strokes
such as `C-x` and `M-x`. Separate multiple keys with spaces.
`send TEXT` types text without submitting it. `help` lists the commands.

Use `--rows 27 --columns 100` to set the initial size, or
`resize ROWS COLUMNS` during a session. `--timeout` sets the limit in seconds
for waits and input. `stop`, end of stdin, and interrupt signals trigger
cleanup. When a command fails, the diagnostic on stderr includes the path to
the retained raw PTY stream. A failed wait also lists the wait condition,
recent input, the process state, and the last visible screen. The default
log goes to `MITTEN_PTY_LOG_DIR` when it is set, or the temporary directory.
Use `--raw-log PATH` with a new file path to choose where to keep that stream
on any run.

## Scenarios

Each prompt triggers the selected scenario, except that the setup scenarios
affect session setup and echo prompts as `message` does. The default is
`message` over ACP v2. Use `--acp-version 1` to check v1. In every scenario,
the agent advertises account quota and answers `quota/status` with a fixed
snapshot for `M-x quota`.

| Scenario | Behavior |
| --- | --- |
| `message` | Echoes the text of the prompt in a reply. |
| `activity` | Emits thinking text and a tool call with progress and completion updates. The tool starts with expanded transcript details. |
| `markdown` | Replies with a heading, list, Unicode text, and a fenced code block. |
| `permission` | Presents Allow once and Reject once, then reports the selection or dismissal in the transcript. |
| `form` | Uses ACP v2 to request a required name and a target with two choices, then reports the submitted values. |
| `setup` | Lists a saved session without a working directory, creates sessions whose `model` and `mode` settings have no category, and rejects changes to them. If preset settings make Mitten request `session/options`, the agent never answers. |
| `setup-diagnostic` | Behaves like `setup`, and also writes an invalid message when it receives `session/options`. |

For the form, run the tool with `--scenario form` and enter these commands.

```text
send Configure the target
key enter
wait Review fixture settings
send Tester
wait Tester
key tab down
wait (*) Linux
screen
key tab
wait-highlight > Submit answer
key enter
wait Fixture form: accept (Tester, Linux)
screen
stop
```

## Run the focused checks

Run the decoder, scenario, and cleanup checks with the same interpreter.

```sh
.venv/bin/python tests/tui_check_test.py "$PWD/build/mitten"
.venv/bin/python tests/pty_screen_test.py
```

CTest registers these checks as `Mitten.TuiCheck` and
`TestSupport.PtyScreen`, together with the other
[screen-assertion tests](test-strategy.md#current-ci), when the configured
Python interpreter can import pyte. Add `-DMITTEN_REQUIRE_PYTE=ON` to make
configuration fail instead of skipping them.

```sh
cmake -S . -B build -DBUILD_TESTING=ON -DPython3_EXECUTABLE="$PWD/.venv/bin/python"
tools/verify.sh test build -R '^(Mitten\.TuiCheck|TestSupport\.PtyScreen)$'
```

See [local verification](test-strategy.md#local-verification) for choosing
the build target and test scope.
