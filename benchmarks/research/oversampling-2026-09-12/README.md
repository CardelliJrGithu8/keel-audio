# Matched oversampling and ADAA: evidence record

> **Archived evidence** from Codex's work of 2026-09-11/12, kept as a dated record. The raw logs
> and captures, and the `build/` trees and `%TEMP%` staging directories named below, are not in git.
> Its counts of SDK checks and of skipped 'unavailable' validators describe Codex's sandbox, where the
> external validators were not installed; the reviewed state's evidence is in STATE.md and its commit.

Windows x64, 2026-09-12, Intel Core i9-14900HX, MSVC 19.44.35228.0 and clang-cl 22.1.8.
The original [EXPERIMENT.md](EXPERIMENT.md) fixes the transfer, filter and measurement
conditions. This experiment composes existing KEEL DSP in an installed example;
it introduces no stable public DSP wrapper or changed DSP arithmetic. See
[OVERSAMPLED_WAVESHAPING.md](../../../docs/OVERSAMPLED_WAVESHAPING.md) and ADR-0038.

## Measurement grid and interpretation

Four curves: hard clip, two-point cubic saturation, linear five-point folder and
cubic five-point folder. Saturation knots are (-1,-1),(1,1); folder knots are
(-3,-1),(-1,1),(0,0),(1,-1),(3,1). All six 1x/2x/4x memoryless/ADAA modes use the
same transfer and drive. The oversampler uses 63-tap beta-9 half-band filters.
Float input/filter/output samples, double drive and nonlinear arithmetic.

Coherent bins 683/2731/5461, drives 2/4, 32768 measured samples at 48 kHz. One full
period is rendered first to fill all histories; no startup transient enters the
measurement. Sum non-harmonic power relative to each output's own fundamental.
Exclude DC and aliases coinciding with intended odd harmonics. Record fundamental
amplitude and peak too: this metric does not measure total error or listening preference.

All four compiler/configuration runs have the following ranges for 4x ADAA versus
1x memoryless. [quality.csv](quality.csv) retains 576 rows and
[linear-response.csv](linear-response.csv) retains 60 response rows:

| Transfer | Minimum reduction | Maximum reduction |
|---|---:|---:|
| Hard clip | 22.243167 dB | 51.203797 dB |
| Cubic saturation | 15.055340 dB | 66.815537 dB |
| Linear folder | 22.246440 dB | 53.061858 dB |
| Cubic folder | 14.350290 dB | 63.656959 dB |

The >=12 dB gate passes without relaxation. Compared with oversampling alone,
adding ADAA improved this grid by 1.232122..19.512489 dB at 2x and
0.244484..25.077596 dB at 4x. The smallest benefit is modest; this supports an
explicit choice rather than a universal superiority or default-change claim.

The linear-response test separately measures five coherent tones up to ~20 kHz.
Relative complex response agrees with exp(-j*w/(2*factor))*cos(w/(2*factor))
within the declared 2e-4 bound. At ~20 kHz the total gain is -11.739040 dB at 1x
ADAA, -2.025125 dB at 2x and -0.488228 dB at 4x. Absolute phase also matches
nominal delays 0.5/31.25/47.125 outer samples. Memoryless delays are 0/31/47.
This is not pure delay or integer host compensation. Output FIR ringing reaches
1.301020145 peak despite transfer values being inside [-1,1].

## Independent reference and negative control

A dense causal FIR implementation with explicit zero stuffing and decimation,
plus an independent analytic cubic primitive, checks the example to 2e-5 float.
It uses public design coefficients but none of the polyphase processing/history
code. A separate Python SDK oracle derives the Kaiser prototype and uses dense
FIR and Hermite/Simpson curve integration. Exact block replay, channel isolation,
reset, rejected-call state preservation and guarded processing are also tested.

A deliberately wrong composition places shaping AFTER decimation. It fails 6895
of 12349 reference assertions in [post-decimation-negative.log](post-decimation-negative.log).
The restored implementation passes. Restoration writes fresh source timestamps,
so the prior slice's stale-object issue is avoided. An initial include used the
higher-ring audio Buffer; it failed compilation because dsp correctly lacks that
dependency. The example uses base's aligned scratch allocation instead, keeping
its dependencies within the existing units' layers.

## CPU measurements

Each timed mono callback processes 512 samples of an 11-cycle sine at drive 4
through the five-point cubic folder. Includes full input validation and output
consumption; excludes preparation, file I/O and rendering. Minimum duration
0.25 seconds per case; performance-core mask 0xffff. Release results:

| Mode | MSVC median ns/outer sample | clang-cl median ns/outer sample |
|---|---:|---:|
| 1x adaa | 12.1582 | 9.1309 |
| 1x memoryless | 5.4199 | 3.7354 |
| 2x adaa | 39.0625 | 24.7070 |
| 2x memoryless | 21.9727 | 18.7500 |
| 4x adaa | 74.2188 | 65.0391 |
| 4x memoryless | 52.9297 | 50.1953 |

The <=1000 ns/outer-sample budget passes. Raw [MSVC](msvc-release.json) and
[clang-cl](clangcl-release.json) files retain p99, maximum, means and batch counts.
Release allocation fields are null, not measured zero. This is not a worst-case
callback deadline or a whole-framework comparison. Earlier research snapshots
and CI baselines are unchanged.

## Validation and adoption

All four Windows compiler/configuration runs pass 47 CTest suites each; ASan passes
46. All four ODR audits and layering/docs/SBOM/install checks pass. DSP has 47
harness cases: Guarded passes all; Release passes 46 and skips one existing
allocation-interposition-only case. All five new composition cases pass on every leg.
SDK smoke passes 315 checks, skips four unavailable external-validator invocations
and fails none. Its audit covers 440 text files, 218 public headers (five fragments)
and nine licence texts. [validation.json](validation.json) records the final counts
and iteration repairs; [source-sha256.json](source-sha256.json) fixes 18 source/consumer files. It renders all six modes with exact block replay and compares every
stereo output sample against independent integrals/FIR processing. It also checks
nominal-delay reporting and rejection of invalid factors, methods and source bounds.
No native Mac/Linux or actual DAW validation is claimed.

The first full MSVC Guarded run caught an invalid Windows-encoded punctuation byte
in the prior cubic guide during the CLI documentation-site test. The guide's byte
was repaired to UTF-8; original test output is retained in
`build/m61-oversampling-msvc-Guarded-encoding-failure-ctest.log`. This was a real
documentation defect, not a DSP failure. The full rerun passes. MSVC Release also
caught an assertion-only variable in the new processor fixture; `maybe_unused`
resolved it without changing DSP behavior. Its initial log is retained at
`build/m61-oversampling-msvc-Release-unused-fixture-build.log`; all four legs were
rebuilt and rerun after the repair.

Adopt the measured installed example and guidance: the required checks pass.
Do not yet add a general public wrapper: integer host latency, fractional dry/wet
alignment, bypass transitions and mode-change lifecycle need explicit decisions.
The example preserves frame counts, leaves startup delay and truncates FIR tails.
It is appropriate for controlled offline comparisons with timing/level matching.

## Reproduce

```powershell
scripts/win-env.cmd cmake --preset win-msvc -B build/oversampling-msvc -DKEEL_BUILD_UI=OFF -DKEEL_BUILD_BENCHMARKS=ON
scripts/win-env.cmd cmake --build build/oversampling-msvc --config Guarded --target keel_dsp_tests keel_processor_conformance
./build/oversampling-msvc/Guarded/keel_dsp_tests.exe --filter dsp_oversampled_shaping
scripts/win-env.cmd cmake --build build/oversampling-msvc --config Release --target keel_dsp_bench
./build/oversampling-msvc/Release/keel_dsp_bench.exe --filter dsp_oversampled_shaping_ --json fresh-oversampling.json --min-seconds 0.25
```

Repeat with `win-clangcl`, full configurations/ASan and the external SDK script.
Recorded trees are `build/codex-review-{msvc,clangcl}`, `build/codex-moduleinfo-asan`
and `build/codex-adaa-bench-{msvc,clangcl}`; logs use `build/m61-oversampling-*`.
SDK staging is `%TEMP%/keel oversampled shaping sdk 20260912`. Save new measurements
separately; preserve original hypotheses, negative controls and source records.
