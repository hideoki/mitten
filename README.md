# mitten

[![Tests](https://github.com/hideoki/mitten/actions/workflows/tests.yml/badge.svg?branch=main)](https://github.com/hideoki/mitten/actions/workflows/tests.yml)

Mitten is a unified TUI frontend for AI agents via ACP (Agent Client Protocol).
It communicates over stdio. ACP v1 is the default, and the draft ACP v2
protocol is available as an opt-in preview.

## Features

- Open conversations in multiple buffers, switch between them with `C-x b`,
  and browse saved sessions to pick up where you left off. Each open buffer
  keeps its draft and scroll position.
- Edit prompts with Emacs-style keybindings, search saved prompts across
  sessions, and open drafts in an external editor.
- Find workspace files with `@` and mention them inline. Queue and manage
  explicit attachments separately, or reuse prompt snippets with fill-in fields.
- Follow streaming Markdown replies, plans, and reported context usage.
  Search the conversation and inspect tool output and file diffs.
- Review tool permission requests, answer agent questions, and change session
  settings such as the model and reasoning effort.
- With ACP v2, send follow-up prompts during a turn and inspect background
  work reported by the agent.

Feature availability depends on the agent and ACP version.

## Quick start

### Build and install

Install Git, CMake 3.31 or later, and a C++23 toolchain. CMake uses Git to
fetch FTXUI, Glaze, and CLI20 on the first configure.

On Debian 13, use GCC 14 and Ninja. Add `-G Ninja` to the first
`cmake -S` command for each build directory.

Run these commands from the root of the mitten checkout.

```sh
cmake -S . -B build -DBUILD_TESTING=OFF -DCMAKE_INSTALL_BINDIR=bin
cmake --build build
cmake --install build --prefix "$HOME/.local"
export PATH="$HOME/.local/bin:$PATH"
```

The executable is installed at `~/.local/bin/mitten`. Add the `export` line
to your shell startup file if `~/.local/bin` is missing from your `PATH`.

### Launch an agent

Install the ACP adapter for your agent and make sure it is on your `PATH`.
If sign-in is required, use the agent's usual sign-in flow first. Run one of
these commands from the project directory you want the agent to work in.

```sh
mitten -- claude-agent-acp  # Claude Code
mitten -- codex-acp         # Codex
```

Use `mitten -- my-agent-acp arg1 arg2` to launch another stdio ACP agent.
Arguments after `--` are passed to the agent command.

To try the ACP v2 preview with a compatible agent, pass `--acp-v2` before
`--`.

```sh
mitten --acp-v2 -- my-agent-acp
```

See the [usage guide](docs/user/usage.md) for presets and keybindings and the
[agent compatibility matrix](docs/user/agent-compatibility.md) for tested adapters.

## Run the tests

```sh
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

CMake also fetches GoogleTest when tests are enabled.

## Development

The [documentation index](docs/README.md) lists the user guides, the current
technical references, and the archive. Start with the
[technical specification](docs/technical/specification.md) for behavior and
limits or the [architecture](docs/technical/architecture.md) for implementation
boundaries and invariants.

Mitten has been built and tested only on macOS and Debian 13. The maintainer
uses Mitten only on macOS.

AI agents write all the code for this project.
