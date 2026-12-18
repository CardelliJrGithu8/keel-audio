# M56-C1 fixed-ratio conversion evidence

> **Archived evidence** from Codex's work of 2026-09-11/12, kept as a dated record. The raw logs
> and captures, and the `build/` trees and `%TEMP%` staging directories named below, are not in git.
> Its counts of SDK checks and of skipped 'unavailable' validators describe Codex's sandbox, where the
> external validators were not installed; the reviewed state's evidence is in STATE.md and its commit.

Windows x64, Intel Core i9-14900HX; MSVC 19.44 and clang-cl 22.1.8. All implementation and fixtures
are original KEEL code. Design, predeclared quality gates, usage and limits:
[RATE_CONVERSION.md](../../../docs/RATE_CONVERSION.md). This directory is a research snapshot,
separate from established CI performance baselines.

## Contents

- Eight `*-tones.log` / `*-response.log` files: four compiler/configuration legs, nine ratios in
  each of two fixtures. Float streaming tone residuals and double-coefficient dense DTFT scans.
- `msvc-release.json` and `clangcl-release.json`, plus raw benchmark logs: four CPU cases per
  compiler. The harness used the performance-core mask 0xffff and a 0.25-second minimum per case.
- `unscaled-cutoff-regression.log`: deliberately remove ratio scaling from the lowpass cutoff;
  four assertions fail. This is a negative control, not the accepted implementation.
- `summary.json`: all 72 quality rows, worst observed values and SHA-256 of measured source/test,
  integration, example and SDK-probe code. `summarize.py` regenerates it from captured logs and
  the current source bytes; do not run it against changed sources and call that the old evidence.

The scan checks 17 interphases and 257 frequencies per band. Its worst observed passband error
is about 0.000016814 dB and worst downsampling stopband about -119.276 dB. Tone reconstruction
error is about -119.37 dB or better on these fixtures. Upsampling stopband sentinel cells (-300)
are converted to null in JSON. They are not measurements of 300 dB rejection. Passband residual
includes imaging, phase and amplitude errors; it is not an isolated image-bin measurement.

Release median times per 512 **input** frames (not output frames):

| Fixture | MSVC | clang-cl |
|---|---:|---:|
| Float, 44.1k to 48k | 69.4 us | 76.9 us |
| Double, 44.1k to 48k | 72.0 us | 64.4 us |
| Float, 96k to 44.1k | 61.7 us | 67.6 us |
| Double, 96k to 44.1k | 62.2 us | 56.0 us |

This is scalar processing with double accumulation, a retained stream and consumption of every
output by the benchmark. Plan design and final flush are excluded. The results establish cost on
this machine, not a callback deadline, speedup, all-ratio estimate or comparison with another
framework. Use the raw p99/max values when assessing variability. Release allocation fields are
null; Guarded conformance provides allocation evidence.

## Reproduce

Build the `keel_dsp_tests` and `keel_dsp_bench` targets with `KEEL_BUILD_BENCHMARKS=ON`, UI disabled,
in a Visual Studio x64 developer shell (`scripts/win-env.cmd` sets it up). For example:

```powershell
scripts/win-env.cmd cmake --preset win-msvc -B build/rate-msvc -DKEEL_BUILD_UI=OFF -DKEEL_BUILD_BENCHMARKS=ON
scripts/win-env.cmd cmake --build build/rate-msvc --config Release --target keel_dsp_tests keel_dsp_bench
./build/rate-msvc/Release/keel_dsp_tests.exe --filter dsp_rate_converter_quality
./build/rate-msvc/Release/keel_dsp_tests.exe --filter dsp_rate_plan_dense
./build/rate-msvc/Release/keel_dsp_bench.exe --filter dsp_rate --json fresh-rate.json --min-seconds 0.25
```

Repeat with `win-clangcl` and Guarded for quality; keep timings in Release. The recorded test trees
were `build/codex-review-{msvc,clangcl}` and benchmark trees `build/codex-adaa-bench-{msvc,clangcl}`.
Capture fresh logs separately, then compare their numeric rows with this snapshot. The complete
test suite also exercises direct formula/chirp references, impulse/DC, counts/flush, tiny block
plans, overlapping spans, exact long-run timing and processor conformance. SDK smoke builds the
installed WAVE converter and generated products, with logs in `build/m56-rate-sdk-smoke.log`.
