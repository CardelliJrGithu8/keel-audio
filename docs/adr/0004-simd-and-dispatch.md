# ADR-0004: In-house SIMD abstraction with multi-target compilation and runtime dispatch

Status: Accepted (2026-09-03)

## Context

SIMD must be foundational (R-PERF-01/02): voices, grains, modulation and kernels are designed as batches. The audio DSP operation set is small and stable (load/store, arithmetic, FMA, min/max/abs, compare/select, shuffles for interleaving, horizontal sums, a handful of transcendental approximations). x86 machines in the field span SSE4.2-only to AVX-512; ARM64 has NEON everywhere. Shipping one binary requires runtime dispatch, which brings one-definition-rule hazards when the same inline function is compiled with different instruction sets.

## Options

- **A. In-house typed vector abstraction (`simd::Vec<T, N>`, `native<T>`), intrinsics per instruction set, scalar fallback, hot kernels compiled once per target in per-target namespaces, dispatch table filled at startup.** Bounded scope; full ownership; API shaped for audio.
- **B. Google Highway (Apache-2.0/BSD-3).** Mature multi-target machinery and wide operation coverage; couples the entire DSP layer to its idioms and macros; heavier than needed.
- **C. Compiler vector extensions and auto-vectorisation.** Not available on MSVC; auto-vectorisation is unreliable for recursive filters and gather-heavy code.
- **D. `std::simd` (C++26).** Not portable across the minimum toolchains.

## Decision

Option A, with these rules:

1. Targets: x86-64-v2 (SSE4.2) baseline, AVX2+FMA, optional AVX-512 (off by default until benchmarks justify it); NEON baseline on ARM64. `KEEL_X86_BASELINE=v3` collapses dispatch for products that require AVX2.
2. Multi-target translation units are compiled by `keel_add_simd_kernels` once per target with target-specific flags; all code inside them lives in a macro-defined per-target namespace.
3. ODR rule: a header included from a multi-target unit is either target-namespaced or contains no inline function that performs floating-point loops; `scripts/odr_audit.py` inspects object symbols and fails the build on duplicate cross-target definitions.
4. Every kernel lands with a scalar reference, an equivalence test across targets (documented ULP tolerance) and a benchmark; no kernel is vectorised before a benchmark exists (P10).
5. Raw intrinsics appear only inside `simd`.

Highway remains a benchmark reference for our kernels; if our numbers fall materially short after M3, this ADR is revisited.

## Consequences

- We own a vector layer of a few thousand lines and its maintenance across new instruction sets.
- Multi-target builds increase compile time for kernel units only.
- Results may differ within tolerance between dispatch targets (FMA versus separate multiply-add); determinism is guaranteed per target, not across targets (REALTIME_SAFETY.md RS-12).
- The layer grows with its users, not ahead of them: M20 added `Vec<double, 2>` and `Vec<double, 4>` (AVX, or a pair of SSE2 halves; NEON pairs), conversions between the lane types and gathers (`gather` from one base, `gatherLanes` from a base per lane: `vgatherdps` on AVX2 with absolute addresses, scalar loads elsewhere) because the grain kernels keep positions in double lanes and read a different source per lane.

- M28 added the first voice batches: `dsp::OscillatorLanes` / `dsp::SvfLanes` (structure-of-arrays state for N voices) and lane steps that follow the scalar oscillator and filter expression for expression, so a lane is the scalar voice bit for bit on every target; the poly synth compiles its voice kernel per target and keeps the scalar loop as the reference edition. The layer itself needed nothing new.
- M32 added the envelope lanes (`dsp::AdsrLanes`, the stage machine as selects) and the modulation runtime's own per-target kernels (a source's envelopes ticked eight voices per vector, a destination's terms summed eight voices at a time), the runtime's scalar path kept as the reference edition and held to bit identity on every target; again nothing new in the layer.
- 2026-11-12, the framework review's second pass (docs/reviews/2026-11-12-review-follow-up.md, section 4), which read this layer for the first time. (a) Dispatch takes the avx2 target only on a processor with every instruction set its units are compiled for - AVX2, FMA, F16C, BMI1, BMI2, LZCNT and POPCNT, `base::CpuFeatures::x86v3` - where it asked for AVX2 and FMA. (b) `simd::toInt32Wrapped` converts a whole number modulo 2^32, for an index into a ring; `toInt32` saturates, and the grain kernels' use of it sent every read of a live ring to the ring's first frames once 2^31 frames had been written. (c) `min` and `max` have a stated rule for a NaN (`a < b ? a : b`), which the x86 instructions follow and NEON's do not. (d) `audio::add` with a gain is a product and a sum in a kernel's body as in its tail, and a ramp's gain is computed from the frame's index in both, so neither depends on how the host cut the block or on the target: for these two, rule 4's tolerance is zero. (e) The primary templates are described as what they are, a fallback that nothing builds. The NEON side of (b) and (c), and the order of its horizontal sum, were changed by reading: no ARM64 build exists here, and they are NOT VERIFIED.

## Revisit when

M3 benchmarks show our kernels more than 20 % slower than a Highway reference on the same algorithm, or `std::simd` becomes available on all minimum toolchains.
