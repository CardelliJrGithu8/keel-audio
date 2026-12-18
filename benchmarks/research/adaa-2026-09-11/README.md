# First-order antialiased clipping: measured fixture

> **Archived evidence** from Codex's work of 2026-09-11/12, kept as a dated record. The raw logs
> and captures, and the `build/` trees and `%TEMP%` staging directories named below, are not in git.
> Its counts of SDK checks and of skipped 'unavailable' validators describe Codex's sandbox, where the
> external validators were not installed; the reviewed state's evidence is in STATE.md and its commit.

2026-09-11, Windows x64, Intel Core i9-14900HX. MSVC 19.44 and clang-cl 22.1.8.
CPU runs were sequential after builds/tests finished; the harness pinned to mask `0xffff`, the
16 performance-core logical processors. These are one-machine exploratory results, not portable
performance guarantees or a comparison with another framework. No listening study was performed.

`quality.csv` collects 48 rows: two compilers, Guarded/Release, two curves, three coherent tones
and two drive levels. The four `*-quality.txt` files retain the test output. The metric counts
non-harmonic FFT-bin power relative to each output's own fundamental; coincident aliases are not
counted. Refer to [NONLINEAR_DSP.md](../../../docs/NONLINEAR_DSP.md) for the definition and limits.
`initial-quality-failure.txt` retains the two cubic cases that disproved the initial >=6 dB
hypothesis. Revised regression floors are explicit, and the algorithm was not altered to hide it.

| Tone Hz | Drive | Hard reduction dB | Cubic reduction dB |
|---|---|---|---|
| 1000.488281 | 2 | 7.113949 | 5.889006 |
| 1000.488281 | 4 | 8.133039 | 5.440438 |
| 4000.488281 | 2 | 8.257473 | 7.207332 |
| 4000.488281 | 4 | 6.918269 | 7.269232 |
| 7999.511719 | 2 | 17.376464 | 20.210324 |
| 7999.511719 | 4 | 16.407861 | 15.647694 |

These displayed rows are MSVC Release; all four legs met their regression floors. Curves, gain
changes and frequency response differ from a naive memoryless processor: the result is not a
claim of equivalent audio with only less noise.

CPU JSON files are unedited harness output, including median/p99, pinning and unavailable Release
allocation counters. Samples are a 512-frame coherent 11-cycle sine at drive 4. Every output is
consumed, and this common overhead is included in the timing.

| Benchmark | MSVC ns/sample | clang-cl ns/sample |
|---|---|---|
| ADAA hard, float | 2.5391 | 1.7456 |
| ADAA cubic, float | 2.5635 | 1.4343 |
| ADAA hard, double | 2.5391 | 1.6357 |
| ADAA cubic, double | 2.4658 | 1.4832 |
| Memoryless hard, float | 1.2695 | 0.4562 |
| Memoryless cubic, float | 1.1902 | 0.8728 |

Reproduction from a Windows developer environment:

```powershell
scripts/win-env.cmd cmake --preset win-msvc -B build/codex-adaa-bench-msvc -DKEEL_BUILD_UI=OFF -DKEEL_BUILD_TESTS=OFF -DKEEL_BUILD_EXAMPLES=OFF -DKEEL_BUILD_PRODUCTS=OFF -DKEEL_BUILD_TOOLS=OFF
scripts/win-env.cmd cmake --build build/codex-adaa-bench-msvc --config Release --target keel_dsp_bench
build/codex-adaa-bench-msvc/Release/keel_dsp_bench.exe --filter adaa --json adaa.json --min-seconds 0.25
build/codex-adaa-bench-msvc/Release/keel_dsp_bench.exe --filter memoryless --json memoryless.json --min-seconds 0.25
build/codex-review-msvc/Guarded/keel_dsp_tests.exe --filter dsp_adaa_clipper_alias_reduction_table
```

Repeat with `win-clangcl` and its own build directory. Configure/build the ordinary test tree
before the last command. `provenance.json` records the dirty working-tree status, baseline Git HEAD
and hashes of the tested sources/data; HEAD alone does not identify this uncommitted implementation.

Verification for this slice: all four compiler/configuration builds and 46-suite CTest runs passed;
the ASan leg passed 45 suites; ODR, layering, documentation, SBOM and SDK audits passed. Both benchmark
sources compiled in Guarded/Release on both compilers. SDK smoke passed 153 checks, skipped four
unavailable external validators, and failed none. The product/controller work in that broad SDK run
is inherited coverage; the new DSP checks are the four external float/double clipper probe runs.
