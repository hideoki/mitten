# CI performance record

**Historical measurements.** These numbers describe the revisions and
runners named below. They do not define current CI policy; see the
[test strategy](../technical/test-strategy.md). The selections projected here
come from the [unimplemented proposals](../archive/test-ci-proposals.md)
under [#44](https://github.com/hideoki/mitten/issues/44).

## Baseline and projected cost

The [serial GitHub Actions run for `02a179b`](https://github.com/hideoki/mitten/actions/runs/46082482423)
provides the comparison below. Configure, build, and job duration come from
step or job timestamps, and CTest durations come from the test logs.

| Runner | Configure | Build | CTest wall time | PTY cases and summed duration | Full job |
| --- | ---: | ---: | ---: | ---: | ---: |
| Debian 13 | 9 s | 256 s | 98.58 s (316 cases) | 49 (85.64 s) | 390 s |
| macOS 26 | 13 s | 63 s | 167.44 s (317 cases) | 49 (140.81 s) | 248 s |

The extra macOS case checks extended ACLs on an owner-only protocol log.
The four spinner tests took 11.26 s on Debian and 18.77 s on macOS.
The four shared/dedicated protocol matrix cases took 12.24 s and 18.71 s.
Those are the total costs of the candidate groups. Any retained scenarios
and replacement checks still contribute to the total.

| Proposed selection | Estimate from the serial baseline | Coverage trade-off |
| --- | --- | --- |
| Debian PR, `core` alone | 267 cases, about 13 s in CTest. | Wire and subprocess coverage, with no built-executable terminal interaction. |
| Debian PR, `core` + `smoke` | 272 cases, about 23 s in CTest and about 314 s for the job. | About 10 s over core alone buys five terminal scenarios. Compared with both full PR jobs, a routine PR saves about 5.4 runner-minutes before manual checks. |
| macOS `main`, `core` + `platform-sensitive` | 285 cases, about 75 s in CTest and 155 s for the job. | Saves about 1.5 runner-minutes on each code update. Thirty-two PTY cases move to full macOS verification. Debian still runs all 49. |
| Full manual or release | Same selections and baseline job durations as today. | Both platforms exercise every applicable regression at the candidate revision. |

The estimates subtract the summed durations of omitted cases and keep the
other job steps fixed. They model runner time for one reference run.
Debian build time still dominates PR feedback, and the macOS reduction on
`main` saves runner time while the Debian full job remains the longer job.

The [serial run for `5bb222a`](https://github.com/hideoki/mitten/actions/runs/46119906878)
passed 318 cases in 94.98 s on Debian and 319 cases in 186.56 s on macOS.
The respective build steps took 180 s and 63 s. The two runs show how
much build and test duration can vary.

### Local parallelism check

On macOS 15.7.3 (arm64, Apple Clang 17, CMake 4.5), both full runs for
`5bb222a` passed all 319 tests. CTest took 120.16 s at `--parallel 1` and
57.64 s at `--parallel 2` in one run per setting. The record does not measure repeatability or
wall time on the CI runners.

## Parallel CTest on CI runners

[#77](https://github.com/hideoki/mitten/issues/77) compared serial CTest
with `--parallel 2` on both CI runners at
[`85f4419`](https://github.com/hideoki/mitten/commit/85f441959c9f1c3147c9395c691a29c12fce2e60).
Six manual runs of the Tests workflow, dispatched alternately in each mode,
ran the full suite with the same build settings and inventory: 446 cases on
Debian 13, including 57 PTY cases, and 447 on macOS 26. Configure, build, and
job durations come from step and job timestamps, and CTest durations from the
`Total Test time (real)` line of each log.

| Runner | Mode | Run | Configure | Build | CTest | Job |
| --- | --- | --- | ---: | ---: | ---: | ---: |
| Debian 13 | serial | [48930889096](https://github.com/hideoki/mitten/actions/runs/48930889096) | 8 s | 201 s | 137.52 s | 371 s |
| Debian 13 | serial | [48930906185](https://github.com/hideoki/mitten/actions/runs/48930906185) | 9 s | 186 s | 136.81 s | 363 s |
| Debian 13 | serial | [48930917956](https://github.com/hideoki/mitten/actions/runs/48930917956) | 8 s | 229 s | 138.48 s | 404 s |
| Debian 13 | `--parallel 2` | [48930899983](https://github.com/hideoki/mitten/actions/runs/48930899983) | 8 s | 153 s | 68.04 s | 255 s |
| Debian 13 | `--parallel 2` | [48930912251](https://github.com/hideoki/mitten/actions/runs/48930912251) | 6 s | 203 s | 69.55 s | 307 s |
| Debian 13 | `--parallel 2` | [48930923892](https://github.com/hideoki/mitten/actions/runs/48930923892) | 8 s | 157 s | 67.98 s | 263 s |
| macOS 26 | serial | [48930889096](https://github.com/hideoki/mitten/actions/runs/48930889096) | 18 s | 130 s | 296.67 s | 463 s |
| macOS 26 | serial | [48930906185](https://github.com/hideoki/mitten/actions/runs/48930906185) | 15 s | 134 s | 298.19 s | 459 s |
| macOS 26 | serial | [48930917956](https://github.com/hideoki/mitten/actions/runs/48930917956) | 16 s | 148 s | 299.34 s | 476 s |
| macOS 26 | `--parallel 2` | [48930899983](https://github.com/hideoki/mitten/actions/runs/48930899983) | 18 s | 113 s | 150.34 s | 293 s |
| macOS 26 | `--parallel 2` | [48930912251](https://github.com/hideoki/mitten/actions/runs/48930912251) | 21 s | 136 s | 156.65 s | 327 s |
| macOS 26 | `--parallel 2` | [48930923892](https://github.com/hideoki/mitten/actions/runs/48930923892) | 18 s | 179 s | 156.95 s | 373 s |

| Runner | Mode | Mean CTest | Mean job |
| --- | --- | ---: | ---: |
| Debian 13 | serial | 137.6 s | 379 s |
| Debian 13 | `--parallel 2` | 68.5 s | 275 s |
| macOS 26 | serial | 298.1 s | 466 s |
| macOS 26 | `--parallel 2` | 154.6 s | 331 s |

All twelve jobs passed every case, with no failures or timeouts. Two-way
execution halved CTest time on Debian and cut it by 48% on macOS. Build time,
which CTest settings do not affect, varied by up to 66 s between runs in the
same mode, so mean job time fell by about 100 s on Debian and 135 s on macOS.
Pull requests run the smaller `core` and `smoke` selection, so their saving is
proportionally smaller.

Individual cases did not slow down noticeably under two-way execution. The
slowest case, `Mitten.TuiCheck`, took at most 11.24 s serially and 11.17 s in
parallel on Debian, and 18.13 s and 18.71 s on macOS, against its 40 s timeout.
On macOS, the next slowest cases, `Mitten.SessionWorkspaceRoots` and
`Mitten.Spinner.braille`, peaked at 13.69 s of 30 s and 10.26 s of 20 s.

Before the runs, an audit of the suite at the same revision found no resource
shared between cases, so no case needed a CTest resource lock or serial
execution:

- Each GoogleTest case runs in its own process. File-based cases create
  `mkdtemp` directories, and the session manager title flags include the
  process ID.
- Python scenarios create `TemporaryDirectory` roots and point
  `XDG_CONFIG_HOME`, and where needed `XDG_STATE_HOME` or `HOME`, at them.
  CMake also gives every PTY case its own `XDG_STATE_HOME` and PTY log
  directory under the build tree.
- `PtyTerminal` and `mitten_pty` kill and reap the Mitten child on failure.
  PTY waits use bounded deadlines on observed output rather than fixed sleeps.

A local Linux host with four cores (CMake 4.5, GCC 14) also ran the 446-case suite
at `85f4419` three times in each mode. All runs passed in 136.37–137.44 s
serially and 68.00–68.46 s at `--parallel 2`. Two stress runs at
`--parallel 4` passed in about 34.3 s each.


## Limitations

The baseline and projection figures each come from one run on the stated
revision and environment. The two serial CI runs show how much build and test
duration can vary between runs. The parallel comparison repeats each mode three
times on one revision and on one day, so it does not show long-term variance
in runner capacity. The projections subtract summed durations of omitted cases and keep
other job steps fixed, so they are estimates and not measurements of an
implemented selection.
