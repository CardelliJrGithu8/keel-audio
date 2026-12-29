# ADR-0033 — Separate fixed-ratio filter design from streaming state

Status: accepted (M56-C1 framework and installed example, 2026-09-12).

## Context

The native-rate sampler and bounded WAVE reader need a measured rate converter before pitched
voices or mixed-rate assets are safe product claims. Existing Sinc8/Sinc16 interpolation does not
supply a complete streaming SRC contract or the declared downsampling rejection. Existing 2x/4x
oversampling remains appropriate for its own workload.

## Options

Extend short interpolation tables; add a fixed-ratio coefficient plan and a separate mono stream;
or start with continuously variable pitch, multichannel asset ownership and optimized kernels.
The latter mixes quality, scheduling and lifetime changes before their independent contracts exist.

## Decision

Add `dsp::RateConversionPlan` and `RateConverter<float/double>`. A stable-address plan contains
double Kaiser-windowed sinc phase rows, prepared outside realtime and immutable while borrowed.
Use 1024 interpolated phases, beta 12, radius ceil(96/min(1,output/input)), cutoff .94 of the lower
Nyquist and DC-normalized rows. Restrict positive integer rate terms to 1e9 and their ratio to
1/8..8. Store no table proportional to the ratio denominator. Document a 90..100% transition band
and measure <=0.01 dB passband error and >=100 dB stopband rejection before adoption.

Each mono converter has fixed history and an exact quotient/remainder clock. Input and output
counts are independent; callers must preserve unconsumed input. Flush closes input, pads zero and
emits exactly ceil(N*output/input) total samples, aligned at time zero and trimmed to source
duration. Report input-frame lookahead; the product owns live buffering and output-rate latency.
Reject invalid/overlapping calls without mutation. Reset is O(1). Non-finite samples propagate.

No allocation, I/O, locks, shared mutable plan state or reference counting is added to processing.
Plan lifetime is a caller-owned borrow: stop all readers before replacing/freeing it. Separate
channel states can share a plan concurrently. Rate changes require reprepare/reset; there is no
continuous automation or page-cache integration in this slice. Tests and original implementation
use public DSP mathematics, not another framework's source/API.

## Consequences

An installed command-line example converts real WAVE files using bounded input and per-channel
histories. The example's separately buffered output has its own explicit cap. Dense response scans,
rendered tones, a direct formula reference, chirps, duration/partition/lifetime contracts, RT
guards and processor conformance provide quality/correctness evidence. A deliberately unscaled
downsampling cutoff must fail. Raw research records include CPU data and exact source hashes.

The scalar path may be expensive for many voices and wide ratio extremes; the table can exceed
12 MB at 1/8. Equal-rate conversion still filters. End padding can ring and the FIR can overshoot.
Neither double coefficients nor sampled rejection measurements establish an end-to-end double
plug-in path, perfect reconstruction, all-ratio quality proof or deadline guarantee.

## Revisit when

Integrate fixed-pitch sampler voices only after defining interpolation history, page lookahead,
seeks/loop boundaries, envelopes and note timing in both rate domains. Add ratio automation through
a separately measured continuity/aliasing design. Optimize only against this reference path and
record quality/cost equivalence. Asset retirement and parallel page leases remain separate work.
