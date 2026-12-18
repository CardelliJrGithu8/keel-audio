# ADR-0036 — Prepare bounded custom curves for first-order ADAA

Status: accepted (M61 custom-curve slice, 2026-09-12).

## Context

The analytic hard/cubic `AdaaClipper` supports two fixed transfers. Product developers also need
custom saturation, asymmetric distortion and wavefolding without deriving and stabilizing an
antiderivative for every curve. Published piecewise-polynomial and integrated-table research
motivates a prepared representation; sources and measured limits are in
[PIECEWISE_WAVESHAPING.md](../PIECEWISE_WAVESHAPING.md).

## Decision

Add `dsp::PiecewiseCurve` and `AdaaWaveshaper<float/double>`. The former owns fixed storage for
2..64 continuous linear points, with constant tails. Validate finite input/output bounds and
minimum spacing before writing; failure preserves the old curve. The latter borrows one
immutable curve and stores one previous input per channel. Stable-address curve storage must
outlive all borrowers; reprepare/destruction requires stopping every reader. This introduces
no new publication, retirement, morphing or asynchronous ownership mechanism.

The generic path averages each declared linear segment exactly up to roundoff. A binary search
locates each endpoint; two local trapezoids plus a tree of wholly covered segment areas produce
the average. Global antiderivative subtraction is rejected because a small interval after a
large accumulated area loses precision. A full scan is bounded but scales with every crossed
segment; the fixed tree bounds the interior query to seven levels. A general numerically
sampled antiderivative adds approximation choices that are unnecessary for these linear curves.

Input coordinates are in [-64,64], spacing >=1e-9, outputs in [-16,16]. These bounds keep
prepared widths/reciprocals/areas finite and support normalized audio with external drive/gain.
They do not imply unity-bounded or zero-DC output. Constant endpoint extensions allow all finite
float/double samples, including extremes. Scale distances only to prevent overflow, use local
weights near joins, and handle non-finite input with zero output and history reset.

Preparation uses no heap. The curve object stays below 3 KiB; channel state is below 32 bytes.
All sample arithmetic is double. The live path has no transcendental calls, I/O, allocations or
locks, and is checked by Clang function effects and Guarded tests. Block partition does not
change state advancement or summation order. Exactly in-place processing is supported.

## Consequences

For linear transfer the response remains `(1+z^-1)/2`, with half-sample nominal delay and
high-frequency attenuation. It cannot serve as a transparent limiter/delay or a compensated
feedback element by itself. Curves with nonzero output at zero emit DC. Curve changes/restarts
are abrupt. The existing analytic clipper remains supported and cheaper for its fixed shapes.

The SDK ships a user-curve WAVE renderer. It exercises the shared curve and independent stereo
histories with external installed headers/libraries; generated-product probes cover both
sample types. No previous public layout, persisted state, parameter or plugin identity changes.

The numerical/quality/cost gates are in
[EXPERIMENT.md](../../benchmarks/research/curves-2026-09-12/EXPERIMENT.md). Independent integration,
analytic equivalence, near-join precision, block replay and realtime checks precede promotion.
A deliberate global-prefix variant fails four local-precision assertions. The restored tree
passes. Coherent hard/folding tones meet the >=6 dB alias-reduction gate; benchmarks satisfy the
specified CPU/storage budgets. These are fixture-specific findings, not all-curve guarantees.

## Deferred

Rounded polynomial corners, explicit discontinuities, second-order kernels, generic integrated
lookup tables, live curve editing/morphing, oversampling comparisons, feedback/circuit modeling,
SIMD and audible real-host product acceptance require their own designs and evidence.
