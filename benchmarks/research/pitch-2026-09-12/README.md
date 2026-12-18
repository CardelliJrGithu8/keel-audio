# M56-B2 fixed-pitch sampler evidence

> **Archived evidence** from Codex's work of 2026-09-11/12, kept as a dated record. The raw logs
> and captures, and the `build/` trees and `%TEMP%` staging directories named below, are not in git.
> Its counts of SDK checks and of skipped 'unavailable' validators describe Codex's sandbox, where the
> external validators were not installed; the reviewed state's evidence is in STATE.md and its commit.

Windows x64, Intel Core i9-14900HX; MSVC 19.44.35228.0 and clang-cl 22.1.8. Scope and ownership:
[STREAM_SAMPLER.md](../../../docs/STREAM_SAMPLER.md), [ADR-0034](../../../docs/adr/0034-fixed-pitch-stream-sampler.md).
This snapshot is separate from established CI baselines. Prior SRC/ADAA research records and
their source hashes remain unchanged; the sampler reuses the measured converter arithmetic.

## Recorded CPU cost

Each timed callback renders 512 **output** frames, mono, from a 128-frame loop in a single
128-frame cache page. The page is loaded before timing; disk servicing, file/plan preparation and
note creation are excluded. Native cases use 48 kHz output and unity pitch. Pitched cases use
44.1 kHz output, 48 kHz source and 2/1 pitch: source increment 320/147. All voices share one plan.
Every output is consumed by the benchmark; that overhead is included. The harness pins to the
performance-core mask 0xffff and uses a 0.25-second minimum per case. Release allocations are
unavailable (null); Guarded tests establish processing allocation safety.

| Median per callback | MSVC | clang-cl |
|---|---:|---:|
| Native, one voice | 1.044 us | 0.734 us |
| Native, eight voices | 7.775 us | 5.000 us |
| Pitched, one voice | 132.0 us | 143.5 us |
| Pitched, eight voices | 1054.9 us | 1169.4 us |

The eight-voice pitched p99 values were 1182.4/1260.1 us. Raw JSON also contains max, means,
iterations, CPU features and pinning. These fixtures have different rates/pitch/filtering; the
table reports costs rather than a quality-equivalent speedup. It does not establish disk
deadlines, stereo/high-polyphony scaling, other ratios, other loop sizes or framework rankings.

## Correctness evidence

Six pitched sampler tests add resident-SRC reference renders, tiny/mixed block partitions,
one-frame loops, one-shots, source offsets, 1/8..8 increments, output-time envelopes, fractional
cursors, budgets/deduplication, restart/steal/move, conservative missing-history recovery and a
preloaded processor callback. The native eight-case suite remains green. A separate DSP test
checks allocation-free restart and inert rejection of an unprepared plan.

`unreset-seek-regression.log` deliberately leaves the converter at its old source position on
seek and fails 32 assertions. The original code is restored; `sampler-tests.log` records all 14
passing cases. Source hashes are in `source-sha256.json`. Do not regenerate them for changed code
and treat them as this measurement's provenance.

All four Windows compiler/configuration runs passed 47 CTest suites; ASan passed 46. ODR,
layering/docs/SBOM/install audits passed. SDK smoke passed 215 checks with four unavailable-validator
skips, including the installed C/E/G renderer, 48k-to-44.1k playback, stereo signals and identical
31/512-frame block replays. Logs are `build/m56-pitch-*` and
`%TEMP%/keel pitched sampler sdk 20260912/logs`. No real-host/Mac/Linux result is claimed.

## Reproduce

In a Visual Studio x64 developer shell, or through the repository's environment wrapper:

```powershell
scripts/win-env.cmd cmake --preset win-msvc -B build/pitch-msvc -DKEEL_BUILD_UI=OFF -DKEEL_BUILD_BENCHMARKS=ON
scripts/win-env.cmd cmake --build build/pitch-msvc --config Release --target keel_sampler_tests keel_sampler_bench
./build/pitch-msvc/Release/keel_sampler_tests.exe
./build/pitch-msvc/Release/keel_sampler_bench.exe --filter sampler_ --json fresh-pitch.json --min-seconds 0.25
```

Repeat with `win-clangcl`; run correctness in Guarded as well. Recorded test trees were
`build/codex-review-{msvc,clangcl}` and benchmark trees `build/codex-adaa-bench-{msvc,clangcl}`.
Keep fresh results separate and compare with the archived JSON rather than overwriting it.
