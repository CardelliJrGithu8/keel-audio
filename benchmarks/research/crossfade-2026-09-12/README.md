# M56-B3 streamed loop crossfade evidence

> **Archived evidence** from Codex's work of 2026-09-11/12, kept as a dated record. The raw logs
> and captures, and the `build/` trees and `%TEMP%` staging directories named below, are not in git.
> Its counts of SDK checks and of skipped 'unavailable' validators describe Codex's sandbox, where the
> external validators were not installed; the reviewed state's evidence is in STATE.md and its commit.

Windows x64, Intel Core i9-14900HX; MSVC 19.44.35228.0 and clang-cl 22.1.8. Design and scope:
[STREAM_SAMPLER.md](../../../docs/STREAM_SAMPLER.md),
[ADR-0035](../../../docs/adr/0035-stream-sampler-loop-crossfades.md).
These research measurements are separate from established CI baselines. Earlier pitch, SRC
and ADAA snapshots and their source hashes remain unchanged.

## CPU cost

Each callback produces 512 **output** frames, mono, from a 128-frame loop in one 128-frame cache
page loaded before timing. File I/O, servicing, preparation and note creation are excluded.
Crossfade cases overlap 32 source frames, making the steady period 96; control cases use zero
overlap and a 128-frame period. Native output is 48 kHz, unity pitch. Pitched output is 44.1 kHz,
source 48 kHz, pitch 2/1: source increment 320/147. Voices share one prepared filter plan.
All output samples are consumed inside timing. The harness pins to performance-core mask
0xffff and uses a 0.25-second minimum per case. Both compiler runs followed completed SDK and
test runs. Release allocation counters are unavailable (null); Guarded tests cover RT allocation.

| Median per 512 output frames | MSVC | clang-cl |
|---|---:|---:|
| Native, one voice, zero overlap | 1.163 us | 0.794 us |
| Native, one voice, 32-frame overlap | 1.625 us | 1.213 us |
| Native, eight voices, zero overlap | 8.425 us | 5.525 us |
| Native, eight voices, 32-frame overlap | 12.250 us | 8.900 us |
| Pitched, one voice, zero overlap | 133.5 us | 146.5 us |
| Pitched, one voice, 32-frame overlap | 135.6 us | 149.8 us |
| Pitched, eight voices, zero overlap | 1162.0 us | 1223.4 us |
| Pitched, eight voices, 32-frame overlap | 1131.5 us | 1199.2 us |

Eight-voice pitched crossfade p99 was 1217.1/1292.6 us. The raw JSON also records means, maxima,
iterations, batches and CPU features. Different loop periods alter feed geometry; run variation
also affects these short measurements. The lower eight-voice overlap median does not establish
a speedup. This fixture does not measure disk deadlines, other loop lengths/ratios, stereo
scaling or overall framework competitiveness.

## Correctness and integration

All 18 sampler cases pass. Four new cases cover resident source/SRC references, exact block
replays, stereo offsets, 1/8..8 increments, one-frame/half-length/large overlaps, seeks and
fractional cursors, partial misses, secondary-page prefetch, filtered missing history, recovery
and exact scratch-budget rejection with transactional state preservation. Existing event/release
and processor callback tests now include crossfades.

The seam fixture uses a 220 Hz, amplitude-0.4 sine at 48 kHz, region [0,164), overlap 32. It bounds
every first difference from overlap entrance through wrap: largest step <0.04 and <one tenth of
the hard-wrap jump, which is >0.39. This is a specific discontinuous loop fixture, not a universal
quality claim. Substituting the tail for the head contribution fails both reduction assertions.
`disabled-blend-regression.log` records that negative control; `sampler-tests.log` records the
restored implementation. Keep `source-sha256.json` fixed as this snapshot's provenance.

All four MSVC/clang-cl Guarded/Release runs passed 47 CTest suites each; ASan passed 46. All
four ODR audits and layering/docs/SBOM/install checks passed. SDK smoke passed 227 checks,
skipped four unavailable external-validator invocations and failed none. The installed C/E/G
example additionally renders a 512-frame stereo ramp with overlap 128, verifies its 384-source-
frame steady period and exact 31/512-output-frame block replay, and rejects malformed/oversized
overlaps. Its audit covered 432 text files, 215 public headers (five fragments), nine licences.
Logs: `build/m56-crossfade-*`, `%TEMP%/keel loop crossfade sdk 20260912/logs`.
No real-DAW, Mac or Linux acceptance is claimed.

## Reproduce

From a Windows x64 developer shell, or through the repository environment wrapper:

```powershell
scripts/win-env.cmd cmake --preset win-msvc -B build/crossfade-msvc -DKEEL_BUILD_UI=OFF -DKEEL_BUILD_BENCHMARKS=ON
scripts/win-env.cmd cmake --build build/crossfade-msvc --config Release --target keel_sampler_tests keel_sampler_bench
./build/crossfade-msvc/Release/keel_sampler_tests.exe
./build/crossfade-msvc/Release/keel_sampler_bench.exe --filter sampler_ --json fresh-crossfade.json --min-seconds 0.25
```

Repeat with `win-clangcl`, and run correctness in Guarded and ASan as well. Recorded test trees:
`build/codex-review-{msvc,clangcl}`, `build/codex-moduleinfo-asan`. Benchmark trees:
`build/codex-adaa-bench-{msvc,clangcl}`. Write new results separately from this archive.
