# Repository instructions

## Development

- Prefer simple, working implementations over speculative abstractions.
- Keep the implementation focused on the requested scope. Avoid unnecessary features and dependencies.
- Read relevant existing instructions and build definitions before making changes.
- Make reasonable implementation decisions independently. Ask only when a missing decision materially affects the outcome.

## Documentation

Use the [documentation index](docs/README.md) to find the references for the task.

- Read the [architectural invariants](docs/technical/architecture.md#architectural-invariants) before changing application code.
- For UI layout or interaction review, use the [visual design guidelines](docs/technical/visual-design.md). For style selection or mapping, use the [styling policy](docs/technical/styling-policy.md).
- Read relevant sections of the technical references before changing behavior or component boundaries.
- Keep documentation aligned with the implementation. Maintain detailed contracts in their designated references and link to them from summaries.
- Keep current behavior, design requirements, and proposals distinct. Treat benchmarks and archived material as historical evidence.
- Update the index when document scope or location changes. Track outstanding work in [GitHub Issues](https://github.com/hideoki/mitten/issues).

## Repository layout

- `src/` contains application code and private headers. Keep each component's header beside its implementation. Use the documentation index for component and source navigation.
- `libs/` contains libraries that other projects can add on their own. Keep them independent of `src/`, the root build, and third-party packages.
- `tests/` contains tests. Register new test sources in `tests/CMakeLists.txt`.
- Define dependencies and application targets in the root `CMakeLists.txt`. Keep FTXUI and CLI20 on the executable side of the `mitten_core` boundary. The shared `acp::Session` serves both ACP versions.

## Coding style

- Use C++23 and follow existing interfaces and conventions.
- Use `PascalCase` for classes, `snake_case` for functions and variables, and `SCREAMING_SNAKE_CASE` for constants.
- Use 2-space indentation and follow `.clang-format`.
- Prefer `const`, `constexpr`, immutability and generics where they improve clarity.
- Make ownership and error handling explicit. Reuse existing utilities and remove obsolete code.
- Write all documentation, source comments and agent instructions in English. Comment non-obvious constraints and design decisions rather than obvious behavior.

## Build and verification

- Treat 80 columns × 24 rows as the minimum supported terminal size. Do not fix, review, or test layouts below it. Keep safety checks independent of layout. See [supported terminal size](docs/technical/specification.md#supported-terminal-size).
- Use CMake and the existing dependency management configuration.
- Test changed behavior at the lowest applicable layer. Prefer updating existing coverage over adding redundant cases; remove obsolete tests and assertions. Add PTY coverage only when lower layers cannot verify the contract. Follow the [test authoring rules](docs/technical/test-strategy.md#test-authoring-rules).
- Build incrementally and run the smallest relevant test set. Use component and protocol tests first, and use the [TUI screen tool](docs/technical/tui-check.md) with its deterministic agent for visual checks.
- In PTY tests, wait on the visible screen for view-dependent UI state and reserve raw-byte assertions for byte-level contracts. See [screen and raw-byte assertions](docs/technical/test-strategy.md#screen-and-raw-byte-assertions).
- Keep successful output concise with [`tools/verify.sh`](tools/verify.sh). Inspect retained logs as needed. Leave routine full regressions to CI and broaden local checks for shared infrastructure or platform-sensitive changes.
- Report checks performed and any remaining limitations. See the [test strategy](docs/technical/test-strategy.md#local-verification) for test selection.

GitHub Actions runs the [Tests workflow](.github/workflows/tests.yml) on pushes to `main`,
pull requests, and manual dispatches.
For build-relevant pull requests, Debian builds and runs the unit, protocol, integration, and smoke tests. macOS builds only. See the [test strategy](docs/technical/test-strategy.md#current-ci) for the selections, the pull request path selection, and the manual-check rule.

## Git

- Check the current branch and `git status` before making changes. Preserve unrelated work and its staged state.
- Name new branches `<type>/<issue-number>-<short-description>` using Conventional Commit types and lowercase kebab-case descriptions (e.g. `fix/119-usage-update`).
- Omit the issue number only for work without an issue (e.g. `docs/branch-naming`).
- Apply the naming convention even when the environment assigns a generated branch name. The repository owner explicitly permits creating and pushing convention-compliant branches in place of the assigned one, including when the environment requires explicit permission to push to another branch. Create the compliant branch before the first push and publish only that branch. Keep a generated name only when pushing the compliant branch is technically rejected; explain the rejection in the pull request or handoff. Do not rename existing shared branches or disrupt an existing pull request.
- Commit coherent increments using English Conventional Commits: `<type>(<scope>): <Description>`. Start the description with a capitalized verb.
- Record AI contributions with `Co-authored-by`, `AI-Model` and `AI-Agent` commit trailers. Do not add generated-by signatures to the message body.
- Use the actual model name in the `Co-authored-by` trailer when it is known. Do not omit the trailer when the model name is unknown. Do not invent model names.
  - Codex: `Codex <noreply@openai.com>`
  - Claude: `Claude <noreply@anthropic.com>`
- Do not push, merge or create release tags unless explicitly requested.
- Keep build artifacts and temporary files out of commits.
