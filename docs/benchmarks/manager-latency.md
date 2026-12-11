# Manager command latency benchmark

TUI commands wait on a future until the session manager executor runs them.
This record measures that wait under replay, streaming, deadline, and
shutdown workloads. Retiring a connection used to join its stdio worker on
the executor. Closing a dedicated buffer whose agent ignored EOF and TERM
then blocked the close command and every other buffer for about 527 ms. A
transport reaper now joins retired workers, and the same close took 0.1 to
0.3 ms. Loading, resuming, deleting, or renaming a saved session still
waits for the retired children of the same agent to exit. In the other workloads, the longest
probe wait was about 140 ms. It occurred once, when a large replayed
session finished opening.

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
  the executor queue wait plus a constant round trip. It is a proxy for
  the executor part of a TUI command. It excludes input handling,
  rendering, and the work of the command itself.
- `stream` answers one prompt with agent message chunks of the given size.
- `replay` opens a saved session through `session/load`. Each replayed
  turn has a user message, four agent message chunks, a tool start, and
  a completed tool update with text output. The default runs stay below the
  [early-update limit](../technical/specification.md#timeouts-and-resource-limits)
  of 65,536 updates and 64 MiB per open.
- `deadline` repeats the stream with a pending `session/list` and a 50 ms
  control deadline. The driver fails unless the reader sees the timed-out
  list reply before the prompt completes. The executor publishes that
  reply after the expiry drain. The driver reports when the reader saw it
  and the longest probe in flight at that time.
- `shutdown` uses dedicated connections. Each of ten rounds opens a
  second buffer, then closes it while probing the first buffer. The `eof`
  agent exits when its input closes. The `term` agent ignores EOF and exits
  on SIGTERM. The `stubborn` agent ignores both and needs SIGKILL.
- The probe misses stalls shorter than its sleep, and short workloads
  produce few samples. A maximum can also come from host scheduling, as
  the idle maxima show.

## Results

Measured on revision `ed1375d` plus this change, in a Linux 6.18 container
on Ubuntu 24.04 with four vCPUs of an Intel Xeon at 2.10 GHz and GCC 14.2
in Release mode. Each range covers three runs of the `all` mode. Latency
values are microseconds.

| Workload | Frames | Samples per run | p50 | p95 | Max |
| --- | ---: | ---: | ---: | ---: | ---: |
| Idle | — | 2,000–2,006 | 82–96 | 162–186 | 2,060–9,800 |
| Stream, 64 B chunks | 200,000 | 368–386 | 165–200 | 297–408 | 1,858–5,974 |
| Stream, 4 KiB chunks | 20,000 | 124–128 | 1,534–1,597 | 1,838–2,484 | 2,346–6,381 |
| Stream, 64 KiB chunks | 2,000 | 35–36 | 132–761 | 25,598–26,895 | 25,851–39,096 |
| Replay, 8,000 turns, 256 B | 56,001 | 102–114 | 116–136 | 243–400 | 110,994–123,464 |
| Replay, 600 turns, 16 KiB | 4,201 | 49–54 | 1,016–1,677 | 2,210–3,718 | 120,766–139,152 |
| Deadline, 64 B chunks | 200,000 | 366–385 | 186–205 | 346–396 | 1,860–20,101 |
| Deadline, 16 KiB chunks | 10,000 | 89–91 | 5,160–5,342 | 5,577–6,701 | 48,603–55,860 |

Stream throughput was 400,000 to 412,000 frames per second at 64 B, 61,000
to 65,000 at 4 KiB, and 4,400 to 4,700 at 64 KiB. In the deadline runs, the
reader saw the timed-out reply 51 to 78 ms after the prompt with 64 B
chunks and 101 to 107 ms after it with 16 KiB chunks. The probe in flight
at that point waited 0.1 to 11.7 ms with 64 B chunks and 48.6 to 55.9 ms
with 16 KiB chunks.

Shutdown before and after the reaper change, with the same driver. The
before values are from one run, and the after values span three runs. The
close command is the closing buffer's own wait. The probe is the other
buffer's wait during the ten rounds.

| Agent behavior | Close p50, before | Close max, before | Probe max, before | Close p50, after | Close max, after | Probe max, after |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Exits on EOF | 20,122 | 21,566 | 21,061 | 102–127 | 161–197 | 1,394–1,712 |
| Exits on TERM | 273,200 | 283,529 | 282,797 | 95–107 | 168–348 | 959–1,235 |
| Needs KILL | 527,038 | 528,675 | 528,579 | 97–129 | 198–289 | 1,646–2,392 |

### Contributors

The driver measures command waits. The causes below follow from the
workload design and the executor code. They are not timed spans unless
stated.

- **Worker join on retirement.** Measured as the close command's wait. The
  old cost followed the transport's shutdown sequence. The worker notices
  a stop request at its next 20 ms poll, then allows 100 ms for remaining
  output, 150 ms before TERM, and 250 ms before KILL. Closing a dedicated
  buffer, a forced restart, a timeout, and a transport failure all retired
  connections on the executor. The reaper now owns that wait.
  - A graceful restart and the reconnect after terminal sign-in still
    join on the executor, because they route the old worker's trailing
    frames.
  - Loading, resuming, deleting, or renaming a saved session for the same
    agent waits on the executor until that agent's retired children exit.
    A retired child can still hold agent-side session state, such as a
    lock or unflushed history. The close no longer blocks other commands,
    but a later conflicting operation can. Unrelated commands queued
    during its wait wait with it. The driver does not measure this case.
- **Opening a replayed session.** Inferred. The open commits all staged
  early updates in one executor step when the load response arrives. Each
  replay run produced one wait of 111 to 139 ms, while its p95 stayed below
  4 ms. The early-update limit caps the work in this step. Its duration
  depends on the machine.
- **Per-frame cost with large payloads.** Inferred from throughput, about
  4 µs per KiB of text. One iteration drains up to 64 frames before it runs
  a waiting command. A command that arrives during a batch can wait for
  that batch and the next one. This matches the 26 to 39 ms maxima with
  64 KiB frames.
- **Deadline drain.** Inferred. Before an expiry, the executor drains
  everything queued for that generation. The transport receive queue
  limits this to 8,192 frames or 16 MiB. The probe in flight at the
  expiry waited up to 56 ms with 16 KiB frames. The driver does not count
  the frames that the expiry drain processed.

### Remaining options

These were not implemented. The waits above occur once per open or
deadline, or only for frames of tens of KiB.

- Commit staged replay in bounded slices across executor iterations. The
  open would have to stay in its loading state until the last slice.
- Run a waiting command before the next transport batch. This would halve
  the worst wait under large frames, but it changes the documented order of
  frames and commands.
- Track retired children per saved session instead of per agent, so a
  conflicting operation waits only for the child that held that session.
- Defer a conflicting operation until the reaper finishes instead of
  waiting on the executor.
- Complete commands asynchronously in the TUI. The measurements do not
  justify this change.

### Limitations

- The results cover one Linux container configuration and should not be
  read as time bounds elsewhere. macOS and other process-exit behavior
  were not measured.
- Scripted agents produce uniform synthetic text. Real agents interleave
  output with model latency, which leaves more idle time between batches.
- The probe excludes rendering, attachment reads, and other UI-thread work.
  Commands that encode prompts or resolve file mentions add their own
  executor time.
