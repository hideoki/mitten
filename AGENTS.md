# Repository instructions

## Development

- Prefer simple, working implementations over speculative abstractions.
- Keep the implementation focused on the requested scope. Avoid unnecessary features and dependencies.
- Read relevant existing instructions, documentation and build definitions before making changes.
- Make reasonable implementation decisions independently. Ask only when a missing decision materially affects the outcome.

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

## Git

- Check the current branch and `git status` before making changes. Preserve unrelated work and its staged state.
- Commit coherent increments using English Conventional Commits: `<type>(<scope>): <Description>`. Start the description with a capitalized verb.
- Do not add AI attribution, co-author trailers or generated-by signatures unless requested.
- Do not push, merge or create release tags unless explicitly requested.
- Keep build artifacts and temporary files out of commits.

## Tools and communication

- Use `pwd` when unsure of the working directory. Avoid changing to the current directory. Never use `git -C`.
- Use `jq` for command-line JSON processing. Double-quote shell paths containing spaces.
- Be concise, professional and factual. State relevant uncertainties and limitations.
