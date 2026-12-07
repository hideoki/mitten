# mitten

[![Tests](https://github.com/hideoki/mitten/actions/workflows/tests.yml/badge.svg?branch=main)](https://github.com/hideoki/mitten/actions/workflows/tests.yml)

Mitten is a unified TUI frontend for AI agents via the
[Agent Client Protocol (ACP)](https://agentclientprotocol.com/).

It provides a consistent terminal interface for interacting with
ACP-compatible agents, managing multiple sessions, and working across
different projects without leaving the application.

Mitten supports ACP v1 and offers opt-in preview support for the draft ACP v2
protocol.

## Features

- **Multi-agent support** — Use the same terminal interface with Codex,
  Claude, Gemini, or another ACP-compatible agent. Choose an agent command
  or preset when you launch Mitten.
- **Multi-session management** — Run sessions concurrently, switch between
  conversations, and resume previous sessions while keeping drafts and scroll
  positions independent.
- **Flexible agent connections** — Share an agent process across sessions or
  run each session in its own agent process.
- **Multiple workspaces** — Work across different projects and directories
  within a single Mitten instance.
- **Rich terminal interface** — Streaming Markdown, plans, tool output, file
  diffs, context usage, and adjustable levels of conversation detail.
- **Interactive agent management** — Review tool permission requests, respond
  to agent questions, and change models and reasoning settings.
- **Prompt management** — Reusable prompt snippets, searchable prompt history,
  inline file references, and explicit attachments.
- **Agent presets** — Configure agent commands, environment variables, initial
  settings, system prompts, and MCP servers.
- **Customizable interaction** — Configurable keybindings, mouse interaction,
  and integration with external editors and file viewers.
- **ACP v2 preview** — Send follow-up prompts during active turns and inspect
  agent-reported background work.

Feature availability depends on the agent and ACP version. Concurrent turns
on a shared connection depend on the agent.

## Agent Compatibility

Mitten communicates with ACP-compatible agents over stdio.

- [Codex ACP](https://github.com/agentclientprotocol/codex-acp)
- [Claude Agent ACP](https://github.com/agentclientprotocol/claude-agent-acp)
- [Gemini CLI](https://geminicli.com/docs/cli/acp-mode/)

See the [agent compatibility matrix](docs/user/agent-compatibility.md) for
observed behavior and known limitations.

Discover other ACP-compatible agents in the
[ACP Registry](https://agentclientprotocol.com/registry).

## Quick start

### Build and install

Mitten is developed and used on macOS. Builds and automated tests on Debian 13
are part of the development process, but everyday interactive use on Linux
has not been validated. Other platforms have not been tested.

Install Git, CMake 3.31 or later, and a C++23 toolchain. CMake fetches the
required dependencies during configuration.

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
Launch Mitten from your project directory:

```sh
mitten -- codex-acp
mitten -- claude-agent-acp
```

To start with a prompt, such as a GitHub issue, read it from a file or
process substitution:

```sh
mitten --prompt-file <(gh issue view 65) -- codex-acp
```

See the [usage guide](docs/user/usage.md) and
[configuration guide](docs/user/configuration.md) for launching other agents,
agent presets, and ACP version selection.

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
