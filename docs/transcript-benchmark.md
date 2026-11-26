# Long-running session benchmark

The four-session workload reached 427 MiB of resident memory with transcript
views and 231 MiB with session models alone. Each layer kept 92.04 MiB of
the measured payload. In a separate test, snapshot construction rose from
0.83 µs to 2.27 ms as the number of completed tool calls grew from zero to
16,000, with eight cancellable activities throughout.
[GitHub issue #10](https://github.com/hideoki/mitten/issues/10).

## Reproduce the workload

Build the opt-in benchmark in Release mode with the normal Mitten build
dependencies.

```sh
cmake -S . -B cmake-build-transcript-bench -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build cmake-build-transcript-bench --config Release --target mitten_transcript_bench
```

On a single-configuration build, run each command in a fresh process. On a
multi-configuration build, use the executable under `benchmarks/Release/`.

```sh
cmake-build-transcript-bench/benchmarks/mitten_transcript_bench with-view 512 4
cmake-build-transcript-bench/benchmarks/mitten_transcript_bench session-only 512 4
cmake-build-transcript-bench/benchmarks/mitten_transcript_bench scaling
```

The first two modes accept optional turn and session counts. Use
`with-view 16 2` for a smoke run that includes two compactions and one
tool-output burst per session. The benchmark checks the expected entry counts
and payload sizes and exits with an error if they differ.
[Benchmark source](../benchmarks/transcript_bench.cpp).

### Workload and measurement boundaries

- The driver opens four in-memory ACP v2 sessions by default. It overlaps one
  turn per session and interleaves their updates one batch at a time on one
  thread. Each turn sends a user message, eight 768-byte reply chunks, and a
  tool start and completion. Every eighth turn adds a compaction start,
  summary, and completion. Every sixteenth turn streams 384 KiB of terminal
  output and 384 KiB of structured tool text in 32 KiB chunks.
- For each session in a batch, the driver constructs a `SessionSnapshot`
  and drains events. In `with-view` mode it applies those events to a transcript
  view per session. It renders one 100 × 32 pane per batch, rotating the
  visible session after each round of turns. It also times two width changes
  per view and lays out the full retained output of the latest large tool
  and terminal for each view.
- The RSS checkpoints report current process resident set size and the
  peak up to that point. RSS includes allocations outside the measured
  payload, such as indexes, cached display rows, and allocator overhead.
  Payload totals count logical message text, tool text, terminal text, and
  compaction summaries in each transcript. Maximum RSS after the final
  checkpoint can differ during the resize and tool-detail samples.
- The benchmark uses the session update handlers, snapshot constructor,
  transcript renderer, and FTXUI screen drawing. Measurements cover the
  in-memory path. They exclude stdio framing, executor scheduling,
  terminal writes, and event backlogs while the UI is away.

## Baseline on macOS

Measurements use macOS 15.7.3 on an Apple M1 Max with 64 GB of memory and
Apple Clang 17 in Release mode. The production code is from `86b13ca` plus
the benchmark's read-only transcript accessor. Each value below is the
median of three independent runs. The latency columns report the median
of each run's percentile.

### Resident memory and payload

| Turns per session | Session models only (MiB RSS) | Session models and views (MiB RSS) |
| ---: | ---: | ---: |
| 0 | 2.52 | 2.62 |
| 128 | 65.58 | 118.67 |
| 256 | 119.20 | 227.27 |
| 384 | 175.64 | 326.11 |
| 512 | 231.05 | 427.05 |

At 512 turns, each transcript layer had 6,528 entries across four sessions.
Each layer kept 12.03 MiB of user and agent text, 48 MiB of structured tool
text, 32 MiB of terminal text, and 16 KiB from 256 compaction summaries.
The measured payload therefore appears twice in `with-view` mode. The
196 MiB RSS difference also includes view structures and layout caches.
ACP v2 keeps a separate copy of structured content in its activity records
so it can apply partial updates. The payload table counts only the two
transcript models. [Session event emission](../src/acp_v1.cpp),
[ACP v2 activity updates](../src/acp_v2_tools.cpp),
[Transcript model](../src/transcript_content.cpp).

The 128 terminal activities each received 384 KiB and kept the latest
256 KiB. Structured tool text kept its full 384 KiB per burst. The
compaction updates added summaries and left earlier entries in the models.
[Terminal tail and compaction updates](../src/transcript_content.cpp).

### Rendering and snapshot latency

All values are in milliseconds. The detail samples lay out retained tool
output and exclude drawing the resulting rows to the screen. The resize
and detail rows have fewer samples because they run only at the end.

| Operation with views | Samples per run | p50 (ms) | p95 (ms) |
| --- | ---: | ---: | ---: |
| Stream a transcript frame | 4,224 | 0.059 | 0.295 |
| Draw after turn completion | 512 | 0.124 | 0.132 |
| Rebuild after a width change | 8 | 40.456 | 40.603 |
| Lay out 384 KiB of structured tool text | 4 | 4.844 | 5.074 |
| Lay out the 256 KiB terminal tail | 4 | 3.395 | 3.521 |
| Construct a snapshot | 18,944 | 0.020 | 0.041 |

### Cost of historical activities

The `scaling` mode keeps eight live cancellable tool calls and adds completed
tool calls to the same session. It takes 128 samples per history size.
It also times listing transcript activity IDs and filtering those IDs in
separate passes. These columns describe where time is spent. They do not
sum to the snapshot measurement.

| Completed tools | Snapshot p50 (µs) | Snapshot p95 (µs) | List IDs p50 (µs) | Filter IDs p50 (µs) |
| ---: | ---: | ---: | ---: | ---: |
| 0 | 0.83 | 0.92 | 0.08 | 0.29 |
| 1,000 | 110.04 | 114.33 | 11.88 | 89.17 |
| 4,000 | 492.00 | 516.13 | 51.42 | 393.71 |
| 16,000 | 2,271.79 | 2,411.58 | 315.29 | 1,746.38 |

When an ACP v2 session can submit, each snapshot calls
`TranscriptContent::tools()`. That method scans all transcript entries
and builds a vector of activity IDs. The constructor then calls
`Session::can_cancel_activity()` for each ID. The filter looks up the ID
in the activity map before it can rule out a completed tool. The measured
cost rose with completed history even though the resulting snapshot always
contained the same eight cancellable IDs. [Snapshot constructor](../src/session_manager.cpp),
[Transcript enumeration](../src/transcript_content.cpp),
[Cancellation eligibility](../src/acp_v2_tools.cpp).

## Proposed follow-up

1. Maintain the cancellable activity IDs as updates occur and use that set
   to build each snapshot. Update the set for capability and status patches,
   terminal exit, pending cancellation and its reply, and session reset or
   replay. Keep the session-wide eligibility check at publication and command
   time. Verify that late updates and shared IDs across activity kinds still
   work. Repeat the history sweep with the same eight live IDs.
2. Prototype a byte budget for large structured tool-text output at
   ingestion so every retained copy shares the same limit. Keep
   activity headings, status, locations, structured file changes, and useful
   beginning and ending text. Show the number of omitted bytes when a tool
   exceeds its budget. Measure a separate total budget across older
   activities because the current per-terminal cap still allows memory to
   grow with the number of terminals. Keep ordinary conversation text and
   compaction summaries available.
3. Use the two workload modes to measure memory again after that prototype.
   The current RSS difference motivates measuring the cost of sharing
   immutable payloads and keeping display rows for only parts of the
   transcript. Measure the two costs separately before changing ownership
   or layout caching.
