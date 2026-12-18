# ADR-0038 — Measure and expose oversampled shaping as an installed composition

Status: accepted (M61 composition slice, 2026-09-12). Experimental since the review of 2026-09-14.

## Context

KEEL already has half-band oversampling and first-order ADAA for custom curves.
Developers need evidence for their combined quality/cost and a correct composition
they can render. Adding a public wrapper without a fractional latency/bypass policy
would hide integration decisions that belong in a host-facing design.

## Decision

Add a bounded `ShapingPath<Curve>` example, shared by the installed curve-file renderer,
DSP tests and benchmarks. It is not a stable public DSP class. Expose factors 1/2/4
and `adaa|memoryless` in the renderer while retaining its exact default path. Use the
existing FIR and curve units unchanged. No new dependency, public DSP signature,
serialized state or plugin identity is introduced.

One audio owner processes up to two independent channels, with prepared scratch,
1..4096 outer frames per call and bounded drive. Validate all samples before advancing
that channel. Oversampled inputs are bounded to magnitude 64 to keep float FIR state
finite; 1x retains finite-float-extreme behavior. Borrowed curves remain immutable and
alive. All reconfiguration/retirement occurs with processing stopped.

Report nominal delay as a double: the oversampler's 0/31/47 samples plus ADAA's
0.5/factor when enabled. Do not coerce this into a claimed integer host latency.
Explain the accompanying frequency droop, output FIR overshoot and truncated render
tails. Mode and drive changes are not smoothed or made host-block-independent.

## Evidence and consequences

The experiment fixes transfers, filter design, input grid and periodic warmup before
measurement. It records fundamental amplitude and peak alongside normalized alias
power. Independent dense FIR and integral references plus a deliberate misplaced-
nonlinearity regression gate correctness. Current fixture gains support making the
composition available, but do not support a universal mode ranking or default change.

Acceptance passes: 47 CTest suites on all four Windows legs, 46 ASan suites, all four
ODR audits and 315 installed SDK checks (four missing-validator skips). Installed
renders exercise every mode against an independent Python dense-FIR/Hermite reference.
The original >=12 dB grid and CPU gates pass; repaired documentation encoding and
a test-only Release warning, including initial logs, are recorded in the snapshot.
See [OVERSAMPLED_WAVESHAPING.md](../OVERSAMPLED_WAVESHAPING.md) and the preserved
[experiment](../../benchmarks/research/oversampling-2026-09-12/EXPERIMENT.md).

Before a general public wrapper, design and measure fractional alignment, integer
host reporting, dry/wet bypass and live reconfiguration. C2 curves, higher-order ADAA,
new interpolation filters and circuit feedback remain independent research tasks.
