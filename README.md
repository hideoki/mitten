# mitten

[![Tests](https://github.com/hideoki/mitten/actions/workflows/tests.yml/badge.svg?branch=main)](https://github.com/hideoki/mitten/actions/workflows/tests.yml)

Mitten is a terminal interface for AI agents that communicate over standard
input and output (stdio) using the [Agent Client Protocol (ACP)](https://agentclientprotocol.com/).
ACP v1 is the default. You can opt in to the draft ACP v2 protocol.

## Features

- **Multi-agent support** — Use the same terminal interface with Codex,
  Claude, Gemini, or another ACP-compatible agent. Choose an agent command
  or preset when you launch Mitten.
- **Sessions and workspaces** — Keep several conversations open across
  projects, switch between them, and reopen saved sessions. Each open
  conversation keeps its own draft and scroll position.
- **Agent connections** — Share one agent process across sessions or use a
  separate process for each session. On a shared connection, the agent
  determines whether turns can run concurrently.
- **Conversation view** — Follow streaming Markdown replies, agent plans, and
  reported context usage. Search the transcript, change the level of detail,
  and inspect tool output and file diffs.
- **Agent controls** — Review tool permission requests, answer agent
  questions, and change session settings such as the model and reasoning effort.
- **Prompt editing** — Search prompt history, insert snippets with fill-in
  fields, mention workspace files inline, and queue attachments.
- **Agent presets** — Configure the agent command, environment, initial
  settings, and system prompt. ACP v1 also supports preset MCP servers.
- **Terminal controls** — Customize keybindings, use the mouse to navigate
  the transcript, and open drafts and files in external programs.
- **ACP v2 preview** — Send follow-up prompts during active turns and
  inspect background work reported by the agent.

Feature availability depends on the agent and ACP version.

## Agent compatibility

- [Codex ACP](https://github.com/agentclientprotocol/codex-acp)
- [Claude Agent ACP](https://github.com/agentclientprotocol/claude-agent-acp)
- [Gemini CLI](https://geminicli.com/docs/cli/acp-mode/)

See the [agent compatibility matrix](docs/user/agent-compatibility.md) for
observed behavior and known limitations.

Discover other ACP-compatible agents in the
[ACP Registry](https://agentclientprotocol.com/get-started/registry).

## Quick start

### Build and install

The maintainer uses Mitten on macOS. CI builds and tests Mitten on macOS 26
and Debian 13. Routine interactive use on Linux remains unverified.

Install Git, CMake 3.31 or later, and a C++23 toolchain. CMake fetches the
required dependencies with Git during configuration.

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

Install the ACP-compatible agent or adapter and make sure it is on your
`PATH`. If sign-in is required, use the agent's usual sign-in flow first.
From your project directory, run the command for your adapter.

```sh
mitten -- codex-acp
mitten -- claude-agent-acp
```

To try ACP v2 with a compatible adapter, put `--acp-v2` before `--`.
After `--`, give the agent command followed by any arguments it needs.

```sh
mitten --acp-v2 -- codex-acp
```

## Documentation

- [Usage guide](docs/user/usage.md)
- [Configuration](docs/user/configuration.md)
- [Keybindings](docs/user/keybindings.md)
- [Agent compatibility](docs/user/agent-compatibility.md)
- [Documentation index](docs/README.md)

## Run the tests

```sh
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

CMake also fetches GoogleTest when tests are enabled.

## Development

See the [technical specification](docs/technical/specification.md) for
behavior and limits and the [architecture](docs/technical/architecture.md)
for implementation boundaries and invariants.

AI agents write all the code for this project.
