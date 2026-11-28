# Repository instructions

## Development

- Prefer simple, working implementations over speculative abstractions.
- Keep the implementation focused on the requested scope. Avoid unnecessary features and dependencies.
- Read relevant existing instructions and build definitions before making changes.
- Make reasonable implementation decisions independently. Ask only when a missing decision materially affects the outcome.

## Documentation

Start with the [documentation index](docs/README.md). Read the specification
and architecture before changing application code. Consult the remaining
technical references as needed.

- [Technical specification](docs/technical/specification.md) covers current behavior, capabilities, and limits.
- [Architecture](docs/technical/architecture.md) covers component ownership, concurrency, and invariants.
- [Session lifecycle](docs/technical/session-lifecycle.md) details routing, replay, state transitions, and recovery.
- [ACP v2 preview](docs/technical/acp-v2.md) details negotiation, replay, prompt delivery, and activity updates.
- [Transcript benchmark](docs/technical/transcript-benchmark.md) records workload, measurements, and their scope.

Keep the user guides and technical references aligned with the implementation.
Update this list and the index when technical documents change location or
scope. Treat the archive as historical context. Track outstanding work and
proposals in [GitHub Issues](https://github.com/hideoki/mitten/issues).

## Repository layout

- `src/` contains the application and its private headers. Keep each component's header beside its implementation.
  - `main.cpp` parses the command line and selects the agent command.
    `tui.cpp` runs the terminal UI and calls `SessionManager` for session operations.
  - `session_manager.*` and `session_manager_lifecycle.cpp` coordinate connections,
    session commands, message routing, and publications for the TUI.
  - `tui_input.cpp`, `tui_commands.cpp`, and `tui_form.cpp` handle input.
    `tui_render.cpp` and `tui_transcript.*` handle terminal views and conversation history.
  - `agent_config.*` reads and validates agent presets.
  - `stdio_transport.*` manages the agent subprocess, message framing, and I/O on a worker thread.
  - `json_rpc.*` handles JSON-RPC envelopes. `acp_v1.*` manages ACP v1 sessions,
    `acp_v1_turn.cpp` handles prompts and questions, and `acp_v1_updates.cpp` applies session updates.
  - `prompt_attachment.*` prepares prompt content blocks. `prompt_snippet.*` finds and expands saved prompts.
    `elicitation.*` parses forms and validates answers.
  - `line_diff.*` compares tool edits for the permission and tool detail views.
- `tests/` contains GoogleTest sources. Register new test source files in `tests/CMakeLists.txt`.

Define dependencies and application targets in the root `CMakeLists.txt`.
`mitten_core` contains the configuration, transport, JSON-RPC, and ACP code shared by
`mitten` and `mitten_tests`. Keep the FTXUI and CLI20 dependencies on the `mitten` executable.

## Coding style

- Use C++23 and follow existing interfaces and conventions.
- Use `PascalCase` for classes, `snake_case` for functions and variables, and `SCREAMING_SNAKE_CASE` for constants.
- Use 2-space indentation and follow `.clang-format` when present (Google style, 120-column limit by default).
- Prefer `const`, `constexpr`, immutability and generics where they improve clarity.
- Make ownership and error handling explicit. Reuse existing utilities and remove obsolete code.
- Write all documentation, source comments and agent instructions in English. Comment non-obvious constraints and design decisions rather than obvious behavior.

## Build and verification

- Use CMake and the existing dependency management configuration.
- Add or update tests for changed behavior and meaningful edge cases.
- Build and run relevant tests before completing implementation work. Verify actual application behavior when practical.
- Report checks actually performed, failures and remaining limitations. Do not claim unverified behavior works.
- See the [test strategy and CI policy](docs/technical/test-strategy.md) for test layer selection, verification commands, and the proposed CI matrix.

GitHub Actions runs the [Tests workflow](.github/workflows/tests.yml) on pushes to `main`,
pull requests, and manual dispatches.
Its two jobs build with CMake and run CTest on Debian 13 and macOS 26.

## Git

- Check the current branch and `git status` before making changes. Preserve unrelated work and its staged state.
- Commit coherent increments using English Conventional Commits: `<type>(<scope>): <Description>`. Start the description with a capitalized verb.
- Do not add AI attribution, co-author trailers or generated-by signatures unless requested.
- Do not push, merge or create release tags unless explicitly requested.
- Keep build artifacts and temporary files out of commits.
