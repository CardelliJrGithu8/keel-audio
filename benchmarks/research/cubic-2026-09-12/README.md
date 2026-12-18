# C1 cubic curves: research and adoption record

> **Archived evidence** from Codex's work of 2026-09-11/12, kept as a dated record. The raw logs
> and captures, and the `build/` trees and `%TEMP%` staging directories named below, are not in git.
> Its counts of SDK checks and of skipped 'unavailable' validators describe Codex's sandbox, where the
> external validators were not installed; the reviewed state's evidence is in STATE.md and its commit.

Measured 2026-09-12 on Windows x64, Intel Core i9-14900HX, MSVC 19.44.35228.0 and
clang-cl 22.1.8. This working-tree snapshot extends first-order ADAA to smooth custom
curves. [EXPERIMENT.md](EXPERIMENT.md) preserves the original hypothesis and gates.
The algorithm/ownership contract and primary sources are in
[CUBIC_WAVESHAPING.md](../../../docs/CUBIC_WAVESHAPING.md).

## Numerical and behavioral evidence

A separate Hermite-basis implementation with direct harmonic slopes and sequential
Simpson integration checks 10,240 intervals across five fixtures, including 64
nonuniform points and highly uneven spacing. Checks cover interpolation, segment
monotonicity/range and tangents; local intervals near coordinate 64 and adjacent
representable doubles use local-coordinate integration. The double average gate
is 2e-13 absolute. Finite extremes and non-finite recovery, transactional rejection,
block replay and independent borrowers are exercised.

A two-point curve reproduces the analytic SoftCubic transfer, with 2e-13 double /
2e-6 float agreement. The deliberately broken endpoint-trapezoid integration fails
56 assertions in [trapezoid-negative.log](trapezoid-negative.log); the exact cubic
implementation passes. No quality/numerical gate was relaxed. Prepared storage is
3608 bytes, channel state 16 bytes, satisfying the 4 KiB/32-byte budgets. Clang
function effects and Guarded processing/restart probes cover realtime behavior.

## Spectral measurements

32768 coherent float samples, 48 kHz, bins 683/2731/5461, drives 2/4, with periodic
previous-input seeding. Two-point saturation uses (-1,-1),(1,1); the folder uses
(-3,-1),(-1,1),(0,0),(1,-1),(3,1). The cubic interpolation has zero endpoint slopes.
Alias power sums non-harmonic bins relative to EACH output's own fundamental.
DC and aliases coinciding with intended odd harmonics are excluded. The table is
not waveform error, a listening preference or an alias-free claim.

All four compiler/configuration runs agree at the published precision; [quality.csv](quality.csv)
contains 48 rows. Results range from 5.440438 to 20.210324 dB reduction for
soft saturation and 5.006579 to 23.662468 dB for folding, versus the SAME cubic
memoryless transfer. The >=5 dB gate passes, but its weakest fixture has only
0.006579 dB margin: this threshold is specific to the declared grid.

The CSV also records memoryless and ADAA linear curves through the same knots.
Cubic interpolation changes intended harmonics and does not win every comparison.
For example, the ~1 kHz, drive-4 folder improves from linear ADAA -39.038826 dB to
cubic ADAA -48.062862 dB, while the ~4 kHz, drive-4 folder changes from -17.884265
to -15.202236 dB (worse by this metric). This supports an explicit interpolation
choice, not replacing the existing linear curve. The local linear response still
has half-sample nominal delay and high-frequency attenuation.

## CPU measurements

Each callback processes 512 mono samples of an 11-cycle sine at drive 4, with every
output consumed inside timing. Preparation is excluded. Fixtures use the two- and
five-point curves above or 64 equally spaced samples of sin(2*x) over [-4,4]. The
64-point case measures the declared interpolation, not exact sine waveshaping.
Performance-core mask 0xffff, minimum 0.25 seconds per case, Release builds.

| Median ns/sample | MSVC | clang-cl |
|---|---:|---:|
| 2 double | 5.9082 | 4.8096 |
| 2 float | 5.8594 | 4.8828 |
| 5 double | 11.1816 | 7.6172 |
| 5 float | 12.7930 | 7.7881 |
| 64 double | 39.6484 | 19.1406 |
| 64 float | 39.6484 | 18.9453 |
| memoryless 5 float | 5.0293 | 2.8564 |
| memoryless 64 float | 13.3789 | 6.0059 |

The <=200 ns/sample adoption budget passes. Raw [MSVC](msvc-release.json) and
[clang-cl](clangcl-release.json) files retain batch counts, p99, maximum, means and
CPU flags. Release allocation fields are null, not measured zero. This is not a
worst-case deadline or a claim about other CPUs, inputs, file I/O or full products.
Earlier curve and analytic-clipper snapshots remain unchanged.

## Integration and validation

All four Windows compiler/configuration runs pass 47 CTest suites each; ASan passes
46. All four ODR audits, layering/docs/SBOM and installed audits pass. DSP has 42
harness cases: Guarded passes all; Release passes 41 and skips one existing
allocation-interposition-only check. The five new cubic cases pass on every leg.
SDK smoke passes 259 checks, skips four unavailable external-validator invocations
and fails none. Its audit covers 439 text files, 218 public headers (five fragments)
and nine licence texts. [validation.json](validation.json) records the counts.

One initial clang Guarded full run reused the deliberately broken negative-control
object: restoring the file with Copy-Item also restored its older timestamp. Source
bytes were correct but Ninja did not rebuild that object. Forcing a fresh timestamp,
rebuilding and rerunning the full suite resolved it. Keep the initial logs in
`build/m61-cubic-clangcl-Guarded-stale-negative-{build,ctest}.log`; this was not a
changed algorithm, threshold or passing-first-attempt claim. The standalone negative
control is separately preserved. [source-sha256.json](source-sha256.json) records the
16 source/consumer files used by the accepted snapshot.

The processor fixture uses
shared asymmetric curves with independent stereo histories, host block variations,
automation, bypass and reset. This is not real-DAW acceptance.

The SDK example keeps linear interpolation as its default and accepts a final
`cubic` option. SDK smoke compares every stereo output sample with an independent
Hermite/Simpson oracle, checks exact 31/512-frame replay and invalid curve/mode
rejection. Generated external products also exercise float/double cubic curves.
Rebuild SDK consumers for the new defaulted waveshaper template parameter.

## Reproduce

From a Windows x64 developer shell, or with the environment wrapper:

```powershell
scripts/win-env.cmd cmake --preset win-msvc -B build/cubic-msvc -DKEEL_BUILD_UI=OFF -DKEEL_BUILD_BENCHMARKS=ON
scripts/win-env.cmd cmake --build build/cubic-msvc --config Guarded --target keel_dsp_tests keel_processor_conformance
./build/cubic-msvc/Guarded/keel_dsp_tests.exe --filter cubic
scripts/win-env.cmd cmake --build build/cubic-msvc --config Release --target keel_dsp_bench
./build/cubic-msvc/Release/keel_dsp_bench.exe --filter dsp_cubic_ --json fresh-cubic.json --min-seconds 0.25
```

Repeat with `win-clangcl` and all required configurations/ASan/SDK audits. Recorded
build trees: `build/codex-review-{msvc,clangcl}`, `build/codex-moduleinfo-asan`;
benchmarks: `build/codex-adaa-bench-{msvc,clangcl}`. Logs use `build/m61-cubic-*`.
Keep new measurements separate from these fixed research records. Adjustable
fillets, C2 interpolation, higher-order ADAA, oversampling comparisons, live curve
morphing and feedback/circuit compensation remain separate experiments. Native
Mac/Linux execution and real-host acceptance are unverified.
