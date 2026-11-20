# mitten

[![Tests](https://github.com/hideoki/mitten/actions/workflows/tests.yml/badge.svg?branch=main)](https://github.com/hideoki/mitten/actions/workflows/tests.yml)

**Mitten — A lightweight terminal frontend for AI agents.**

Mitten is an Agent Client Protocol (ACP) v1 client for macOS and Debian 13.
It communicates with agents over stdio.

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

## Run the tests

```sh
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

CMake also fetches GoogleTest when tests are enabled.

See [Usage](docs/usage.md) for presets, session browsing, prompt attachments,
tool diffs, permissions, forms, and keybindings.
See [Design](docs/design.md) for the message flow and implementation boundaries.

## Development

AI agents write the code for this project.
