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


## Limitations

Each figure comes from one run on the stated revision and environment. The
two serial CI runs show how much build and test duration can vary between
runs. The projections subtract summed durations of omitted cases and keep
other job steps fixed, so they are estimates and not measurements of an
implemented selection.
