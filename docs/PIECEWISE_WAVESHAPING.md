# Prepared antialiased waveshaping curves

For C1 interpolation through the same points, see [CUBIC_WAVESHAPING.md](CUBIC_WAVESHAPING.md).
`AdaaWaveshaper<Sample>` still defaults to the linear curve; the added template parameter
changes type/symbol identities, so rebuild SDK consumers.

M61 curve slice, 2026-09-12. `dsp::PiecewiseCurve` prepares a user-defined continuous linear
transfer; `dsp::AdaaWaveshaper<float/double>` processes it with first-order antiderivative
antialiasing (ADAA). Include `<keel/dsp/adaa_waveshaper.hpp>` and link `keel::dsp`. This adds
custom saturation, asymmetric distortion and bounded wavefolding to the existing analytic
`AdaaClipper`; it does not replace that faster specialized unit.

## Use and ownership

```cpp
keel::base::NonRealtime nrt;
keel::dsp::PiecewiseCurve curve;
const keel::dsp::CurvePoint points[] = {
    {-3, -1}, {-1, 1}, {0, 0}, {1, -1}, {3, 1},
};
auto prepared = curve.prepare(nrt, points);
if (!prepared) { return; }
keel::dsp::AdaaWaveshaper<float> left, right;
if (!left.prepare(nrt, curve) || !right.prepare(nrt, curve)) { return; }
// One audio owner per channel, with curve storage immutable and alive:
outLeft = left.tick(inLeft * drive);
outRight = right.tick(inRight * drive);
```

A curve owns fixed arrays and has a stable address: copy/move are disabled. It copies 2..64
points on Control. Input coordinates must be finite, strictly increasing, within [-64,64],
with adjacent spacing at least 1e-9. Outputs must be finite and within [-16,16]. Failed
preparation changes nothing. Endpoint values extend constantly outside the coordinate range.
The output values need not be monotonic, symmetric, bounded to unity, or zero at input zero.
There are no jump discontinuities or automatic rounded corners. A sampled smooth curve is
represented by the declared linear segments; this is not exact evaluation of the original curve.

One immutable curve may be shared by independent channel instances. Stop **all** borrowers
before repreparing/destroying its storage. After successful reprepare, reset/restart histories
before resuming. The caller owns publication and retirement; there is no atomic curve pointer,
reference counting, live editor, asynchronous replacement or curve-morphing protocol.

`prepare(nrt, curve)` binds and resets. `restart(curve)` lets the single audio owner borrow an
already prepared curve without allocation, with an abrupt history reset; failure preserves
the old binding and history. The new curve must already satisfy the lifetime contract. Reset
seeds the previous input, zero by default. Non-finite seeds become zero. Unprepared processing
emits zero; non-finite input emits zero and clears history. Every finite input, including the
sample type's extremes, is supported. The caller's floating-point environment governs subnormals.

`process(input, output, frames)` accepts disjoint buffers or exactly in-place operation; partial
overlap is unsupported. Zero frames preserve history and allow null pointers. Per-sample state
and arithmetic are independent of block boundaries. `transfer(input)` is a stateless memoryless
comparison/display path. The curve also exposes `value(x)` and `average(a,b)` without channel
state; an invalid curve or non-finite argument returns zero.

## Numerical design and research basis

ADAA for piecewise-polynomial transfers is described by
[Werner and Azelborn, DAFx 2023](https://www.dafx.de/paper-archive/2023/DAFx23_paper_61.pdf).
[Gabrielli and Squartini, DAFx 2025](https://www.dafx.de/paper-archive/2025/DAFx25_paper_30.pdf)
study numerically integrated lookup tables for nonlinearities. These motivate the prepared-curve
work; KEEL's implementation is original. This slice chooses exact integration of the declared
linear segments. General sampled-antiderivative approximations, higher-order kernels and
polynomial corner rounding remain separate experiments.

For consecutive inputs a and b, output is the average
`integral_0^1 f((1-t)*a + t*b) dt`. Within a linear segment, that is the average of its two
endpoint values. For crossings, KEEL sums the two partial-segment averages with their interval
weights and the areas of wholly crossed segments. Constant tails use the same weighted rule.
Equal inputs take the continuous limit, including at joins. No adjustable epsilon is required.

Preparation stores reciprocal widths and a binary tree of signed segment areas. At runtime,
two binary searches find the endpoint segments; at most seven tree levels sum nodes wholly
inside the interior interval. This avoids subtracting large global antiderivatives to recover
a small local integral, and avoids scanning every crossed segment. Opposing signed areas can
cancel as the mathematics requires, with error local to the requested interval.

Distances are halved only when full differences could overflow, allowing opposite finite
double extremes. Small near-join distances retain full precision. If the caller's DAZ/FTZ mode
collapses a distance to zero, evaluation uses the continuous limit. Final crossing output is
clamped only to the curve's extrema to contain roundoff. No library transcendental, allocation,
file operation, lock or OS call occurs in the processing path. Arithmetic is double for both
sample types; public model buffers remain float.

Curve storage is fixed and below 3 KiB; per-channel state is a borrowed pointer plus one double,
16 bytes on tested Windows x64. `sizeof(PiecewiseCurve)` includes the whole prepared storage;
there is no heap/table budget hidden elsewhere. More points increase search/tree work without
increasing the fixed object size. Do not put large arrays of curve objects on a small audio stack;
construct owned storage on Control.

## Response, quality and cost

For a linear transfer, response is `(1+z^-1)/2`: nominal half-sample group delay, magnitude
`cos(pi*f/fs)`, and a zero at Nyquist. The unit is not a transparent fractional delay. Dry/wet
alignment requires matching that response; the existing integer oversampler delay setting and
host latency field do not automatically compensate it. Curve restarts can click. Feedback
systems need separate stability/response analysis. There is no second-order ADAA or automatic
oversampling in this slice.

If `value(0)==0`, a stopped input has at most one output sample of tail. Other curves may emit
DC indefinitely. There is no output limiter or normalization, and the finite curve bounds allow
values beyond unity. Drive and output gain belong to the product; choose smoothing outside the
curve and test the resulting system.

The [predeclared experiment](../benchmarks/research/curves-2026-09-12/EXPERIMENT.md) requires
independent numerical references, fixed storage, measured alias reduction and a CPU budget.
The [raw results](../benchmarks/research/curves-2026-09-12/README.md) preserve the measurements,
source hashes and a deliberately failing global-prefix subtraction regression.

Six DSP cases cover independent time-domain integration, midpoint quadrature, the analytic
hard clipper, tiny local intervals, all 64 points, joins/adjacent representable inputs, finite
extremes, non-finite recovery, preparation failure, sharing, restart, in-place/block replay,
linear response and RT guards. A custom asymmetric curve also passes processor conformance
for state, layouts, automation, bypass and block partitions. This is DSP integration evidence;
it does not establish transparent bypass of a nonlinear half-sample response.

The coherent-tone fixture uses 32768 samples at 48 kHz, bins 683/2731/5461 (about 1/4/8 kHz),
drives 2/4, a two-point hard clip and the five-point odd wavefolder above. FFT power outside
intended odd harmonics below Nyquist is normalized to each output's own fundamental. Aliases
coincident with intended harmonics are excluded. This measures non-harmonic alias energy,
not total waveform error, preservation of all harmonics or subjective sound quality. The
recorded cases pass the predeclared >=6 dB reduction gate. Arbitrary curves/signals have no such
guarantee; the first-order response still colors the audio.

Release benchmarks process 512 samples of an 11-cycle, drive-4 tone. They cover 2/5/64-point
float/double paths and memoryless controls, with all output consumption timed. On the
i9-14900HX, antialiased medians span 3.32..26.86 ns/sample across the two compilers, below the
150 ns/sample experiment budget. Preparation and file work are excluded; Release allocation
counters are unavailable. These measurements do not establish callback deadlines, other CPUs
or a framework-wide performance advantage.

## Installed example

`examples/curve_shaper` installs to `share/keel/examples/curve_shaper`. It reads user-supplied
whitespace-separated input/output points and renders strict mono/stereo WAVE through the public
SDK. Copy the directory elsewhere, build with `find_package(Keel)` and run:

```powershell
keel-curve-shaper input.wav new-output.wav fold.txt 4 512
```

Its README documents arguments and limits. The input is streamed; the existing WAVE writer
uses a separately bounded output buffer. Non-finite source, invalid curves and existing output
are refused. Output keeps source rate/channel/frame count, does not append the possible tail,
and matches exactly at block sizes 31 and 512. SDK smoke compares stereo output against an
independent integral and also exercises float/double curves from generated external products.

No existing processor, plugin identity, parameter or persisted-state schema changes.
Decision and deferred work: [ADR-0036](adr/0036-prepared-piecewise-waveshaping.md).

The review of 2026-09-14 re-ran the Windows build/test legs and the SDK leg (STATE.md records the
counts). This is automated Windows coverage; real-DAW and native Mac/Linux acceptance remain open.
