# M61 prepared custom-curve ADAA results

> **Archived evidence** from Codex's work of 2026-09-11/12, kept as a dated record. The raw logs
> and captures, and the `build/` trees and `%TEMP%` staging directories named below, are not in git.
> Its counts of SDK checks and of skipped 'unavailable' validators describe Codex's sandbox, where the
> external validators were not installed; the reviewed state's evidence is in STATE.md and its commit.

Windows x64, Intel Core i9-14900HX; MSVC 19.44.35228.0 / clang-cl 22.1.8. See the unchanged
[predeclared experiment](EXPERIMENT.md), [implementation guide](../../../docs/PIECEWISE_WAVESHAPING.md)
and [ADR-0036](../../../docs/adr/0036-prepared-piecewise-waveshaping.md). This snapshot is separate
from CI baselines and the earlier analytic-clipper/SRC/sampler research records.

## Adoption decision

The continuous piecewise-linear candidate passes its declared numerical, alias, memory, CPU
and integration gates. Ship `PiecewiseCurve` and `AdaaWaveshaper<float/double>` with constant
endpoint extensions. Do not infer results for rounded polynomial corners, general numerically
integrated lookup tables, discontinuous curves, second-order kernels or automated curve changes.
The analytic clipper remains supported and less costly for its specialized shapes.

## Numerical evidence

Six DSP cases compare independent integration in time and local trapezoids, 65536-step midpoint
quadrature, analytic hard clipping, extreme finite inputs, tiny intervals near large coordinates,
all 64 points, adjacent representable joins, preparation failure, non-finite recovery, shared
curves, resets, in-place/block replay, the linear response and realtime calls. Gates are 2e-13
absolute for the independent double integral, 1e-6 for midpoint quadrature, and 2e-13/2e-6
for double/float equivalence with the specialized hard clipper. The gates pass.

`global-prefix-negative.log` replaces the local interior-area query with the difference of
two global area prefixes. Four assertions fail on narrow intervals near input 64, with errors
around 3e-6..5e-6 against a 2e-13 tolerance. The local tree query restores those checks;
`dsp-tests.log` records the six passing cases, and `processor-tests.log` records 26 conformance
checks using a shared asymmetric curve and independent channel histories.

Curve storage is 2584 bytes, channel state 16 bytes on this Windows x64 ABI. There are no heap
allocations in curve storage or sample processing. The full DSP suite has 37 registered cases;
Guarded passes all 37, Release passes 36 and skips the existing allocation-interposition-only
test. Runtime allocation evidence comes from Guarded. All six new cases run in both configurations.

## Alias measurements

[quality.csv](quality.csv) contains 48 rows: 12 coherent-tone fixtures on each of the four
compiler/configuration legs. Each uses 32768 samples at 48 kHz, bins 683/2731/5461, drives 2/4,
and seeded history. The two-point curve is hard clipping at +/-1. The five-point odd wavefolder
has coordinates (-3,-1), (-1,1), (0,0), (1,-1), (3,1), with constant tails.

FFT power outside intended odd below-Nyquist harmonics is normalized to each output's own
fundamental. This excludes aliases coincident with intended harmonics, DC and overall waveform
error. Each output's normalization also reflects first-order ADAA's response change.

| Declared curve | Minimum reduction | Maximum reduction |
|---|---:|---:|
| Hard clip | 6.918269 dB | 17.376464 dB |
| Five-point wavefolder | 6.858902 dB | 20.101327 dB |

All rows pass the initial >=6 dB fixture gate; no threshold was relaxed. No universal alias
bound, second-order improvement, subjective preference or alias-free result follows. Linear
operation has `(1+z^-1)/2` response: half-sample nominal delay and high-frequency attenuation.

## CPU measurements

Each timed callback processes 512 mono samples of an 11-cycle sine, drive 4, at a declared
48 kHz rate. Curves and buffers are prepared before timing. Cases use two-point hard clipping,
the five-point wavefolder above, or 64 equally spaced samples of `sin(2*x)` over [-4,4]. The
last case measures the declared piecewise approximation, not exact sine waveshaping.
Every output is consumed inside timing. Both runs pin to performance-core mask 0xffff with
minimum duration 0.25 seconds/case. Raw JSON contains means, p99, maxima, batches and CPU flags.

| Median ns/sample | MSVC | clang-cl |
|---|---:|---:|
| ADAA, 2 points, float | 6.1035 | 3.3203 |
| ADAA, 2 points, double | 5.8838 | 3.5278 |
| ADAA, 5 points, float | 8.5205 | 4.9072 |
| ADAA, 5 points, double | 8.3496 | 5.0903 |
| ADAA, 64 points, float | 26.8555 | 11.9629 |
| ADAA, 64 points, double | 23.8281 | 12.0117 |
| Memoryless, 5 points, float | 4.4800 | 2.3743 |
| Memoryless, 64 points, float | 10.9863 | 5.2734 |

The <=150 ns/sample adoption budget passes for the declared fixtures. Release allocation
fields are null, not measured zeros. These timings exclude curve preparation, file I/O and
SDK rendering; they do not establish worst-case callback deadlines or performance on other
CPUs/signals. The memoryless controls expose the added processing cost with different quality.

## Windows and SDK validation

All four MSVC/clang-cl Guarded/Release runs passed 47 CTest suites each; ASan passed 46. All
four ODR audits and layering/docs/SBOM/install checks passed. SDK smoke passed 247 checks,
skipped four unavailable external-validator invocations and failed none. The installed audit
covered 438 text files, 217 public headers (five fragments) and nine licence texts.

The installed `examples/curve_shaper` loads user-supplied point pairs, streams WAVE input and
renders stereo output at matching frame count/rate. SDK smoke compares every output sample
against an independent piecewise integral, verifies exact 31/512-frame replay, and checks
invalid curves/drive and existing-output preservation. Generated product probes run custom
curves with both sample types. No native Mac/Linux or real-DAW acceptance is claimed.

Logs: `build/m61-curves-*` and `%TEMP%/keel piecewise curves sdk 20260912/logs`.
[validation.json](validation.json) summarizes verified counts. [source-sha256.json](source-sha256.json)
records source provenance; keep it fixed when code changes. Earlier research hashes are untouched.

## Reproduce

From a Visual Studio x64 developer shell, or with the environment wrapper:

```powershell
scripts/win-env.cmd cmake --preset win-msvc -B build/curves-msvc -DKEEL_BUILD_UI=OFF -DKEEL_BUILD_BENCHMARKS=ON
scripts/win-env.cmd cmake --build build/curves-msvc --config Guarded --target keel_dsp_tests keel_processor_conformance
./build/curves-msvc/Guarded/keel_dsp_tests.exe --filter piecewise
scripts/win-env.cmd cmake --build build/curves-msvc --config Release --target keel_dsp_bench
./build/curves-msvc/Release/keel_dsp_bench.exe --filter dsp_piecewise_ --json fresh-curves.json --min-seconds 0.25
```

Repeat with `win-clangcl`, run the full configurations/ASan and the installed SDK script.
Write new measurements separately. Recorded test trees: `build/codex-review-{msvc,clangcl}`,
`build/codex-moduleinfo-asan`; benchmark trees: `build/codex-adaa-bench-{msvc,clangcl}`.
