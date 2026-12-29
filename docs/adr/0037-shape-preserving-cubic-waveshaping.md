# ADR-0037 — Shape-preserving cubic curves for first-order ADAA

Status: accepted (M61 cubic-curve slice, 2026-09-12).

## Context

Linear custom curves make folding and asymmetric distortion available, but their
first derivative jumps at knots. Product developers need a smooth interpolation
option with an explicit transfer and reproducible integration. Smoothness alone
does not guarantee lower aliasing or a preferred sound at every frequency/drive.

## Decision

Add `CubicCurve` with weighted harmonic interior slopes and zero endpoint slopes.
The latter joins constant tails with a continuous first derivative and deliberately
differs from ordinary PCHIP endpoints. Each segment stays inside its endpoint
range and is monotone in the endpoint direction. Use the same point limits,
transactional preparation and immutable stable-address borrowing as PiecewiseCurve.

Prepare Bezier controls and a fixed segment-area tree. Evaluate with de Casteljau
and integrate partial segments in local normalized coordinates using exact cubic
two-point Gauss-Legendre averages. This avoids subtracting close antiderivatives
or rounding narrow-interval midpoints in global coordinates. It adds no dependency
or callback allocation, locks, I/O or transcendental calls. A deliberately broken
trapezoid variant demonstrates that the analytic regression detects the behavior.

Give `AdaaWaveshaper` a compile-time second parameter restricted to the two supported
curve types, defaulting to PiecewiseCurve. This preserves source calls and channel
storage, but changes template type/symbol identities: rebuild SDK consumers. The
linear curve representation and algorithm remain unchanged. No runtime dispatch,
new serialized state or plugin identity is introduced.

## Consequences

This is C1 interpolation through all points, not a configurable local corner fillet
or C2 spline. It changes the transfer between knots. First-order ADAA's half-sample
nominal delay and frequency droop remain; curve changes reset abruptly and require
the documented borrower lifetime discipline. No feedback compensation or universal
alias reduction relative to linear interpolation is promised.

The installed WAVE example exposes a final `linear|cubic` argument, default linear.
SDK tests compare cubic output with an independent Hermite/Simpson reference.
Independent curve tests, analytic soft-clip equivalence, processor conformance,
four Windows build/test legs, ASan, audits and installed consumption gate adoption.
The Windows build/test legs, ASan, the ODR audit and the installed SDK checks pass
(re-run in the review of 2026-09-14). The original >=5 dB fixture
alias and <=200 ns/sample timing gates pass without relaxation. The stale negative
object rebuild/rerun is recorded in the research log.
Scientific sources, measured tradeoffs and reproduction details are in
[CUBIC_WAVESHAPING.md](../CUBIC_WAVESHAPING.md) and the
[experiment](../../benchmarks/research/cubic-2026-09-12/EXPERIMENT.md).

## Deferred

C2 interpolation, adjustable fillets, arbitrary derivative constraints, higher-order
ADAA, integrated tables, curve morphing, feedback/circuit models, SIMD and real-host
acceptance require their own designs and evidence. Native Mac iteration remains deferred.
