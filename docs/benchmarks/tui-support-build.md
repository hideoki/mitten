# TUI support build benchmark

This measurement compares `6524e73` with the change that compiles the
shared TUI rendering sources once into the internal `mitten_tui_support`
static library. Before the change, the application, `mitten_tui_tests`,
and the opt-in transcript benchmark each compiled `tui_markdown.cpp`,
`tui_rows.cpp`, `tui_style.cpp`, `tui_tool_details.cpp`, and
`tui_transcript.cpp`. The record has one run per revision on Ubuntu
24.04.5 (x86_64) with GCC 14.2.0, CMake 4.5.1, Ninja 1.11.1, and four
parallel jobs.

| Release build of `mitten`, `mitten_tests`, `mitten_tui_tests` and `mitten_transcript_bench` | Before | After |
| --- | ---: | ---: |
| Clean: C++ objects | 168 | 158 |
| Clean: shared TUI source objects | 15 | 5 |
| Clean: wall / CPU time | 136.92 s / 511.92 s | 132.23 s / 481.45 s |
| Touch `src/tui_transcript.cpp`: objects / links | 3 / 3 | 1 / 4 |
| Touch `src/tui_transcript.cpp`: wall / CPU time | 5.86 s / 16.48 s | 5.81 s / 5.67 s |
| Touch `src/tui_style.cpp`: objects / links | 3 / 3 | 1 / 4 |
| Touch `src/tui_style.cpp`: wall / CPU time | 1.33 s / 3.25 s | 1.33 s / 1.33 s |

The extra incremental step is the archive of `mitten_tui_support`. With
four jobs, the three duplicate compiles ran in parallel, so incremental
wall time is unchanged while CPU time falls by about two thirds. Clean
builds save ten compiles. CPU time counts the `cmake --build` child
processes, as reported by the shell's `time`. The wall times include all
build steps and reflect this machine and configuration.

At `6524e73`, `mitten_transcript_bench` did not compile because it lacked
the FTXUI private include directory that `tui_tool_details.cpp` uses. The
baseline adds only that include to the benchmark target. The library now
carries the include and Glaze as private dependencies, so the benchmark
builds unchanged.
[Build targets](../../CMakeLists.txt), [Test registration](../../tests/CMakeLists.txt),
[Benchmark targets](../../benchmarks/CMakeLists.txt).

## Reproduce the measurement

Use separate source exports and fresh build directories for the two
revisions. The measured builds reused local dependency sources pinned at
FTXUI `f921fad`, Glaze `2518e75`, CLI20 `85c9cdd`, and GoogleTest `063de7e`.
Point `source`, `build`, and `cached_deps` at the export, build directory,
and directory containing those dependency source trees, respectively.

```sh
cmake -S "$source" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON \
  -DFETCHCONTENT_SOURCE_DIR_FTXUI="$cached_deps/ftxui-src" \
  -DFETCHCONTENT_SOURCE_DIR_GLAZE="$cached_deps/glaze-src" \
  -DFETCHCONTENT_SOURCE_DIR_CLI20="$cached_deps/cli20-src" \
  -DFETCHCONTENT_SOURCE_DIR_GOOGLETEST="$cached_deps/googletest-src"
targets="mitten mitten_tests mitten_tui_tests mitten_transcript_bench"
time -p cmake --build "$build" --parallel 4 --target $targets > "$build/clean.log" 2>&1
cmake --build "$build" --parallel 4 --target $targets

for file in tui_transcript.cpp tui_style.cpp; do
  touch "$source/src/$file"
  time -p cmake --build "$build" --parallel 4 --target $targets \
    > "$build/$file.log" 2>&1
  cmake --build "$build" --parallel 4 --target $targets
done
```

Count `Building CXX object` and `Linking CXX` lines in each log.
