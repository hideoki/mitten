# Session header build benchmark

This measurement compares the revision before the header split (`a35a5a2`)
with the revision that introduces the split (`7520859`). It records one run
per revision on macOS 15.7.3 (24G419, arm64) with Apple Clang 17.0.0
(`clang-1700.6.4.2`), CMake 4.5.0, Ninja 1.13.2, and eight parallel jobs.

| Release build with tests enabled | Before | After | Header-dependent compile units |
| --- | ---: | ---: | ---: |
| Clean | 36.52 s | 29.43 s | |
| Touch `src/acp_v1.hpp` | 16.82 s | 9.47 s | 28 → 10 |
| Touch `src/agent_connection.hpp` | 16.35 s | 9.46 s | 30 → 11 |

Each clean build compiled 154 C++ objects and ran nine link or archive
steps. Each incremental build ran four link or archive steps. The counts in
the last column come from Ninja's recorded header dependencies and match the
compile logs after excluding the generated build-info source. Its timestamp
can trigger an extra compile even with no source edits. The wall times
include all build steps and reflect this machine and configuration.

## Affected compile units

These translation units rebuild after either header changes.

| Target | Translation units |
| --- | --- |
| `mitten_core` | `acp_v1.cpp`, `acp_v1_turn.cpp`, `acp_v1_updates.cpp`, `acp_v2.cpp`, `acp_v2_tools.cpp`, `session_manager.cpp`, `session_manager_lifecycle.cpp` |
| `mitten_tests` | `acp_v1_test.cpp`, `acp_v1_turn_test.cpp`, `acp_v2_test.cpp` |

Touching `agent_connection.hpp` also rebuilds `agent_connection.cpp`.
Both touches previously rebuilt these additional units.

| Target | Translation units |
| --- | --- |
| `mitten` | `tui.cpp`, `tui_auth.cpp`, `tui_catalog.cpp`, `tui_commands.cpp`, `tui_debug.cpp`, `tui_form.cpp`, `tui_input.cpp`, `tui_links.cpp`, `tui_prompt.cpp`, `tui_render.cpp`, `tui_sessions.cpp`, `tui_welcome.cpp` |
| `mitten_core` | `prompt_attachment.cpp`, `session_publication_store.cpp`, `workspace_file_search.cpp` |
| `mitten_tests` | `prompt_attachment_test.cpp`, `session_manager_test.cpp`, `session_publication_store_test.cpp` |

Touching `agent_connection.hpp` also used to rebuild `event_trace.cpp`.

Across the `mitten` and `mitten_tui_tests` targets, the number of compile
units with a Glaze header dependency fell from 17 to 3. The remaining units
use JSON directly and compile `tui_auth.cpp` once and `tui_tool_details.cpp`
twice. The default build selection excludes the opt-in transcript benchmark.
[Manager boundary](../technical/architecture.md#implementation-constraints),
[Build targets](../../CMakeLists.txt).

## Reproduce the measurement

Use separate source exports and fresh build directories for the two
revisions. The measured builds reused local dependency sources pinned at
FTXUI `f921fad`, Glaze `2518e75`, CLI20 `85c9cdd`, and GoogleTest `063de7e`.
Point `source`, `build`, and `cached_deps` at the export, build directory,
and directory containing those dependency source trees, respectively.

```sh
cmake -S "$source" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON -DCMAKE_CXX_COMPILER=/usr/bin/c++ \
  -DFETCHCONTENT_SOURCE_DIR_FTXUI="$cached_deps/ftxui-src" \
  -DFETCHCONTENT_SOURCE_DIR_GLAZE="$cached_deps/glaze-src" \
  -DFETCHCONTENT_SOURCE_DIR_CLI20="$cached_deps/cli20-src" \
  -DFETCHCONTENT_SOURCE_DIR_GOOGLETEST="$cached_deps/googletest-src"
/usr/bin/time -p cmake --build "$build" --parallel 8
ninja -C "$build" -t deps > "$build/deps.txt"
cmake --build "$build" --parallel 8

for header in acp_v1.hpp agent_connection.hpp; do
  touch "$source/src/$header"
  /usr/bin/time -p cmake --build "$build" --parallel 8 \
    > "$build/$header.log" 2>&1
  cmake --build "$build" --parallel 8
done
```

In each touch log, compare the `Building CXX object` lines to the object
entries that list the header in `deps.txt`. Count the objects by target
because a source file can be compiled into more than one target.
