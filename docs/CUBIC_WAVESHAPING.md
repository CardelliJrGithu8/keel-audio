# Shape-preserving cubic waveshaping

`dsp::CubicCurve` adds smooth custom saturation and wavefolding through supplied
points. Pair it with `AdaaWaveshaper<float, CubicCurve>` or the double version for
first-order antiderivative antialiasing (ADAA). It is an optional interpolation
mode: [PiecewiseCurve](PIECEWISE_WAVESHAPING.md) keeps its existing linear transfer.

```cpp
#include <keel/dsp/adaa_waveshaper.hpp>

keel::base::NonRealtime nrt;
keel::dsp::CubicCurve curve; // stable address, outlives every channel
const keel::dsp::CurvePoint points[] = {
    {-3, -1}, {-1, 1}, {0, 0}, {1, -1}, {3, 1}
};
auto prepared = curve.prepare(nrt, points);
if (!prepared) { /* report on Control */ return; }
keel::dsp::AdaaWaveshaper<float, keel::dsp::CubicCurve> channel;
auto bound = channel.prepare(nrt, curve);
if (!bound) { return; }
// On the single audio owner, with valid buffers:
// channel.process(input, output, frames);
```

## Transfer and ownership

- 2..64 finite points, strictly increasing inputs in [-64,64], minimum spacing
  1e-9, outputs in [-16,16]. Preparation copies data into fixed storage; invalid
  preparation preserves the previous curve. No heap allocation is needed.
- Cubics interpolate the supplied ordinates and remain monotone within each
  segment, without overshoot apart from floating-point rounding. Nonmonotone
  point sets, asymmetric transfers and flat sections are supported.
- Interior slopes use a weighted harmonic mean of neighboring secants. Opposite
  signs or a zero secant produce a zero tangent. Both endpoint tangents are zero,
  joining constant tails with a continuous first derivative. This differs from
  ordinary PCHIP endpoint estimation. Second derivatives can jump: this is C1,
  not C2. All finite double inputs are accepted by the constant tails.
- `value(x)` is the memoryless transfer; `derivative(x)` is its first derivative;
  `average(a,b)` is its mean along the straight input interval, including `a==b`.
  Invalid/unprepared calls return zero. The derivative is with respect to the
  curve input; external drive changes the effective slope accordingly.
- Curves are noncopyable and nonmovable. All borrowers must stop before curve
  preparation or destruction. Share immutable curve reads across channels, with
  a separate waveshaper/history for each channel. This API does not publish or
  retire curves across threads. `restart` binds an already prepared curve and
  resets history abruptly; it does not morph between curves.

Windows x64 storage is 3608 bytes per curve and 16 bytes per channel. Processing
uses double arithmetic for both sample types, no allocation, locks, I/O or
transcendental calls. Endpoint searches and the fixed area tree bound the work.
`process` accepts disjoint buffers or exactly in-place buffers; partial overlap is
unsupported. Zero frames allow null pointers and preserve history. Non-finite
samples emit zero and reset history; invalid `reset` seeds history with zero.

## Numerical design and research

Preparation converts the Hermite tangents to two interior Bezier ordinates per
segment. De Casteljau evaluation uses convex blends to avoid cancellation in a
power-basis evaluation. Partial-segment averages use two-point Gauss-Legendre
quadrature, exact for cubic polynomials up to rounding. Integration takes place
in local normalized coordinates, preserving narrow intervals near large knots.
Whole segments use a fixed tree of segment areas. There is no subtraction of two
global antiderivatives and no epsilon-dependent fallback. Large input distances
are scaled only when necessary to avoid overflow.

The tangent formula is documented by
[Fritsch and Butland, SIAM (1984)](https://epubs.siam.org/doi/abs/10.1137/0905021)
and the [official SciPy PCHIP reference](https://docs.scipy.org/doc/scipy/reference/generated/scipy.interpolate.PchipInterpolator.html).
[Werner and Azelborn, DAFx 2023](https://www.dafx.de/paper-archive/2023/DAFx23_paper_61.pdf)
describes piecewise-polynomial waveshaping and ADAA. KEEL's bounded storage,
endpoint convention and interval implementation are original; these sources
introduce no runtime dependency. Decision: [ADR-0037](adr/0037-shape-preserving-cubic-waveshaping.md).

The two-point curve `(-1,-1),(1,1)` is exactly the transfer
`1.5*x - 0.5*x*x*x` inside [-1,1], with constant tails. Tests compare its ADAA
output with the independent analytic `AdaaClipper` SoftCubic implementation.
General curves are checked against a separate Hermite/Simpson reference, including
nonuniform/narrow spacing, adjacent representable inputs, finite extremes,
monotonicity, derivatives, state recovery and partition-independent output.
A deliberate trapezoid-only variant fails 56 analytic-equivalence assertions;
the exact cubic implementation restores passing results.

The declared spectral fixtures show 5.006579–23.662468 dB less alias power than
the same cubic memoryless transfer. All four Windows 47-suite runs and 46 ASan
suites pass, along with four ODR audits and 259 installed-SDK checks (four unavailable
external-validator skips). No native Mac testing was required.

Predeclared gates, raw quality/cost data and validation results are in the
[research record](../benchmarks/research/cubic-2026-09-12/README.md).

## Sound and integration limits

Smooth interpolation changes the transfer between points, so it changes both
intended harmonics and aliasing. It is not automatically superior to the linear
curve. Quality comparisons must use the same transfer when measuring the effect
of ADAA, and name the input frequency/drive. The measured alias metric excludes
DC and aliases coinciding with intended harmonics; it is not total waveform error.

ADAA still has the local linear response `(1+z^-1)/2`: nominal half-sample delay
and high-frequency attenuation. Do not treat it as a transparent delay, a limiter
or automatic feedback compensation. A curve whose value at zero is nonzero can
emit DC. Curves can exceed unity. There is no gain normalization, DC removal,
latency compensation, curve automation or alias-free guarantee.

The installed `examples/curve_shaper` accepts a final optional `linear|cubic`
argument (default `linear`). Existing calls retain their behavior:

```powershell
./build/Release/keel-curve-shaper.exe input.wav cubic.wav fold.txt 4 512 cubic
```

The offline example streams mono/stereo WAVE input and buffers a bounded output,
preserving input rate and frame count. It starts each channel history at zero,
does not trim latency or append the possible one-sample tail, and refuses existing
output files. See its [README](../examples/curve_shaper/README.md).

`AdaaWaveshaper` now has a second template parameter defaulting to `PiecewiseCurve`.
Existing source calls remain valid, and the channel storage size is unchanged;
template type/symbol identities change, so rebuild SDK consumers. No serialized
state, parameter IDs or plugin IDs change. Native Mac/Linux and real-DAW product
acceptance remain outside this Windows-tested slice. Higher-order ADAA, smooth
curve morphing and circuit feedback need separate work. The matched oversampling comparison
and installed 1x/2x/4x modes are now documented in [OVERSAMPLED_WAVESHAPING.md](OVERSAMPLED_WAVESHAPING.md).
