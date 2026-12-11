# Manager command latency benchmark

TUI commands wait on a future until the session manager executor runs them.
This record measures that wait under replay, streaming, deadline, and
shutdown workloads. Retiring a connection used to join its stdio worker on
the executor. Closing a dedicated buffer whose agent ignored EOF and TERM
then blocked the close command and every other buffer for about 527 ms. A
transport reaper now joins retired workers, and the same close takes about
0.1 ms. The other workloads show no stall longer than about 130 ms. The
largest is a bounded, one-time step when a large replayed session finishes
opening.

## Reproduce the workload

Build the opt-in driver in Release mode with the normal Mitten build
dependencies.

```sh
cmake -S . -B cmake-build-manager-bench -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build cmake-build-manager-bench --config Release --target mitten_manager_latency_bench
```

Run every workload, or one of `idle`, `stream`, `replay`, `deadline`, and
`shutdown`. The `stream`, `replay`, and `deadline` modes accept a frame or
turn count and a payload size in bytes for a single custom run.

```sh
cmake-build-manager-bench/benchmarks/mitten_manager_latency_bench all
cmake-build-manager-bench/benchmarks/mitten_manager_latency_bench stream 2000 65536
```

[Benchmark source](../../benchmarks/manager_latency_bench.cpp).

### Workload and measurement boundaries

- Each workload runs a real `SessionManager` with ACP v1 agents scripted in
  `/bin/sh`. The agents write pre-generated JSON-RPC frames with `cat`, so
  they write faster than the executor consumes frames. A reader thread
  consumes publications as the UI does.
- A probe thread calls `connection_command()` for an existing buffer, then
  sleeps 1 ms. The command only reads executor state, so its latency is
  the queue wait plus a constant round trip. The reported percentiles are
  for these probes, not for rendering.
- `stream` answers one prompt with agent message chunks of the given size.
- `replay` opens a saved session through `session/load`. Each replayed
  turn has a user message, four agent message chunks, a tool start, and
  a completed tool update with text output. The default runs stay below the
  [early-update limit](../technical/specification.md#timeouts-and-resource-limits)
  of 65,536 updates and 64 MiB per open.
- `deadline` repeats the stream with a pending `session/list` and a 50 ms
  control deadline. The request expires while frames are still queued, so
  the executor drains everything queued for that generation.
- `shutdown` uses dedicated connections. Each of ten rounds opens a
  second buffer, then closes it while probing the first buffer. The `eof`
  agent exits when its input closes. The `term` agent ignores EOF and exits
  on SIGTERM. The `stubborn` agent ignores both and needs SIGKILL.
- The probe misses stalls shorter than its sleep, and short workloads
  produce few samples. Compare maxima across runs instead of single
  percentiles.

## Results

Measured on revision `ed1375d` plus the reaper change, in a Linux 6.18
container on Ubuntu 24.04 with four vCPUs of an Intel Xeon at 2.10 GHz and
GCC 14.2 in Release mode. All values are microseconds.

| Workload | Frames | Duration | p50 | p95 | p99 | Max |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Idle | — | — | 87 | 164 | 231 | 1,441 |
| Stream, 64 B chunks | 200,000 | 488 ms | 169 | 350 | 477 | 970 |
| Stream, 4 KiB chunks | 20,000 | 307 ms | 1,529 | 1,949 | 2,985 | 3,492 |
| Stream, 64 KiB chunks | 2,000 | 491 ms | 196 | 41,770 | 42,357 | 42,357 |
| Replay, 8,000 turns, 256 B | 56,001 | 283 ms | 219 | 673 | 2,044 | 132,067 |
| Replay, 600 turns, 16 KiB | 4,201 | 253 ms | 1,755 | 2,752 | 130,594 | 130,594 |
| Deadline, 64 B chunks | 200,000 | 506 ms | 190 | 347 | 740 | 3,544 |
| Deadline, 16 KiB chunks | 10,000 | 573 ms | 5,129 | 9,923 | 71,556 | 71,556 |

Shutdown before and after the reaper change, with the same driver. The
close command is the closing buffer's own wait. The probe is the other
buffer's wait during the ten rounds.

| Agent behavior | Close p50, before | Close max, before | Probe max, before | Close p50, after | Close max, after | Probe max, after |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Exits on EOF | 20,122 | 21,566 | 21,061 | 127 | 220 | 411 |
| Exits on TERM | 273,200 | 283,529 | 282,797 | 105 | 155 | 1,994 |
| Needs KILL | 527,038 | 528,675 | 528,579 | 100 | 243 | 2,936 |

### Contributors

- **Worker join on retirement.** The old cost followed the transport's
  shutdown sequence. The worker notices a stop request at its next 20 ms
  poll, then allows 100 ms for remaining output, 150 ms before TERM, and
  250 ms before KILL. Closing a dedicated buffer, a forced restart, a
  timeout, and a transport failure all retired connections on the
  executor. The reaper now owns that wait. A graceful restart and the
  reconnect after terminal sign-in still join on the executor, because they
  route the old worker's trailing frames.
- **Opening a replayed session.** The open commits all staged early updates
  in one executor step when the load response arrives. Both replay
  workloads came close to the update or byte limit and produced one stall
  of about 130 ms. The limit bounds this step.
- **Per-frame cost with large payloads.** Throughput fell from 410,000
  frames per second at 64 B to about 4,100 frames per second at 64 KiB,
  roughly 4 µs per KiB of text. One iteration drains up to 64 frames before
  it runs a waiting command. A command that arrives during a batch can wait
  for that batch and the next, about 40 ms with 64 KiB frames.
- **Deadline drain.** The unlimited drain before an expiry is bounded by
  the transport receive queue of 8,192 frames or 16 MiB. The 16 KiB run
  showed one stall of about 72 ms, consistent with draining a full queue.

### Remaining options

These were not implemented. The measured stalls stay under about 130 ms and
occur once per open or deadline, or only for frames of tens of KiB.

- Commit staged replay in bounded slices across executor iterations. The
  open would have to stay in its loading state until the last slice.
- Run a waiting command before the next transport batch. This would halve
  the worst wait under large frames, but it changes the documented order of
  frames and commands.
- Complete commands asynchronously in the TUI. The measurements do not
  justify this change.

### Limitations

- The results cover one Linux container. macOS and other process-exit
  behavior were not measured.
- Scripted agents produce uniform synthetic text. Real agents interleave
  output with model latency, which leaves more idle time between batches.
- The probe excludes rendering, attachment reads, and other UI-thread work.
  Commands that encode prompts or resolve file mentions add their own
  executor time.
