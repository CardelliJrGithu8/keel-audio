# ADR-0030 — Add a measured first-order antialiased clipper

Status: accepted (M61 nonlinear implementation slice, 2026-09-11).

## Context

KEEL has oversampling and band-limited oscillators, but no reusable nonlinear transfer unit with
antialiasing, numerical edge-case coverage and measured quality/cost. The owner requested new
framework capabilities, including advanced DSP research and construction.

## Options

1. A plain transfer callback: useful but leaves alias control entirely to every product.
2. A universal tabulated or second-order waveshaper: wider scope, table accuracy and additional
   delay/response decisions before a concrete reference exists.
3. Two fixed piecewise curves with exact first-order segment averages: small state, bounded work,
   independently testable mathematics and a baseline for further research.

## Decision

Implement option 3 as `dsp::AdaaClipper<float/double>` with hard and cubic soft curves. Use original
factored equations from the mathematical definition of first-order ADAA, with public research
references in [NONLINEAR_DSP.md](../NONLINEAR_DSP.md). Do not copy another audio framework's code.
Split crossing segments at the curve joins and use scaled weights to avoid cancellation and
overflow. No table, epsilon switch, allocation or transcendental call is needed at runtime.

Keep drive/output smoothing with the caller. Specify one instance per channel, explicit reset,
non-finite recovery, buffer aliasing and the half-sample/filtering tradeoff. Do not retrofit existing
products or claim their integer host latency is automatically correct for this unit.

## Consequences

The first-order algorithm is simple enough to check against independent quadrature. It is not
alias-free, magnitude-transparent or a feedback-circuit replacement. The initial >=6 dB alias
reduction hypothesis failed for two cubic cases; preserve that finding. The regression floors are
6 dB for hard and 5 dB for cubic on the declared fixtures, with CPU reported separately. No overall
framework superiority or listening-test result follows from these measurements.

Tests include both sample types, extreme inputs, deterministic block partitions and processor
conformance; installed-SDK consumers exercise the actual public header. Six benchmark cases
compare first-order processing and memoryless cost. Future SIMD needs its own measured case.

## Revisit when

A product needs stronger alias suppression, arbitrary measured curves, fractional dry/wet
alignment or stateful nonlinear circuits. The separately gated candidates are in
[CAPABILITY_BACKLOG.md](../CAPABILITY_BACKLOG.md). Do not widen this API to promise those features.
