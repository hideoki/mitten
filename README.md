# mitten

**Mitten — A lightweight terminal frontend for AI agents.**

Mitten is an Agent Client Protocol (ACP) v1 client for macOS and Debian 13. It communicates
with agents over stdio.

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
./build/mitten -- my-agent-acp arg1 arg2
```

The build requires CMake 3.31 or later and a C++23 toolchain. CMake fetches FTXUI,
Glaze, CLI20, and GoogleTest on the first configure. Set `-DBUILD_TESTING=OFF` to
build only the application.

On Debian 13, GCC 14 and Ninja can build the project. With CMake 3.31 or later on
your PATH, configure with `cmake -S . -B build -G Ninja` and use the build and
test commands above.

See [Usage](docs/usage.md) for presets, session browsing, prompt attachments,
tool diffs, permissions, forms, and keybindings.
See [Design](docs/design.md) for the message flow and implementation boundaries.
