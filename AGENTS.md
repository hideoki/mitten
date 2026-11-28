# Repository instructions

## Development

- Prefer simple, working implementations over speculative abstractions.
- Keep the implementation focused on the requested scope. Avoid unnecessary features and dependencies.
- Read relevant existing instructions and build definitions before making changes.
- Make reasonable implementation decisions independently. Ask only when a missing decision materially affects the outcome.

## Documentation

Use the [documentation index](docs/README.md) to find the references for the task.

- Read the [architectural invariants](docs/technical/architecture.md#architectural-invariants) before changing application code.
- Read relevant sections of the technical references before changing behavior or component boundaries.
- Keep documentation aligned with implementation. Maintain detailed definitions in the designated reference; link to them elsewhere.
- Keep current behavior, design requirements, and proposals distinct. Treat benchmarks and archived material as historical evidence.
- Update the index when document scope or location changes. Track outstanding work in [GitHub Issues](https://github.com/hideoki/mitten/issues).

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
  - `agent_connection.*` manages negotiation and outbound RPC tracking; `json_rpc.*` handles envelopes.
    `acp_v1.*` implements the shared Session class. `acp_v1_turn.cpp` handles turns and interactions;
    `acp_v1_updates.cpp`, `acp_v2.cpp`, and `acp_v2_tools.cpp` implement version-specific behavior.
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
