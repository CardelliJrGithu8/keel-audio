# Antialiased nonlinear processing

M61 nonlinear slice, 2026-09-11. `dsp::AdaaClipper<float/double>` in
`keel/dsp/include/keel/dsp/adaa_clipper.hpp` supplies first-order antiderivative antialiasing (ADAA)
for hard and cubic soft clipping. No third-party runtime or copied framework implementation is used.

## Use and contract

```cpp
#include <keel/dsp/adaa_clipper.hpp>

keel::dsp::AdaaClipper<float> left{keel::dsp::ClipCurve::SoftCubic};
keel::dsp::AdaaClipper<float> right{keel::dsp::ClipCurve::SoftCubic};
// During processing, with independently smoothed drive/output gain:
outLeft = left.tick(inLeft * drive) * outputGain;
outRight = right.tick(inRight * drive) * outputGain;
// At a transport reset, or before starting a fresh stream:
left.reset();
right.reset();
```

Each channel needs its own instance. `process(input, output, frames)` accepts separate buffers or
exactly in-place operation. Zero frames preserve history; null pointers are allowed for that case.
Partial overlap is unsupported. `reset(previousInput)` can seed the input before the next sample;
the default history is zero. An impulse can leave one sample of tail. The unit is sample-rate
independent and has no preparation, allocation, file access, locking or library transcendental calls.
All methods are single-owner; changing/resetting an instance concurrently with processing is invalid.

Hard clipping clamps at +/-1. SoftCubic is `1.5*x - 0.5*x^3` inside that interval and saturates
outside; its small-signal gain is 1.5. `transfer(x)` exposes the corresponding memoryless curve
without touching history. Both sample types compute internally in double; this does not change the
framework's float canonical model buffers. Non-finite samples emit zero and reset history. Finite
extremes are supported without clipping the input before integration; output stays within +/-1.
Subnormal behavior follows the caller's floating-point environment, including `DenormalGuard`.

## Mathematics and implementation

The first-order method averages a transfer function over the line joining adjacent samples:

`y[n] = integral_0^1 f((1-t)*x[n-1] + t*x[n]) dt`.

Equivalently it is `(F(b)-F(a))/(b-a)` for an antiderivative `F`, with the continuous limit at equal
inputs. The public mathematical basis is [Parker, Zavalishin and Le Bivic, DAFx 2016](https://www.dafx.de/paper-archive/2016/dafxpapers/20-DAFx-16_paper_41-PN.pdf).

KEEL evaluates the two chosen curves using factored polynomial averages and at most three segments
split at -1 and +1. It never directly subtracts nearly equal antiderivative values. Inside the joins,
hard clipping averages `(a+b)/2`; cubic clipping averages
`(a+b)*(3/4-(a*a+b*b)/8)`. Outside contributions are weighted constants. Halving numerator and
denominator distances prevents overflow for opposite finite double extremes. Equal-input evaluation
uses the exact transfer, and only final roundoff is clamped. There is no epsilon tuning parameter.

For a linear transfer, the discrete response is `(1+z^-1)/2`: nominal half-sample group delay and
gain `cos(pi*f/fs)`. That is approximately -0.30 dB at 4 kHz and -1.25 dB at 8 kHz for 48 kHz sampling,
and zero at Nyquist. It is not a pure fractional delay. A matched linear dry path requires matching
this response, not just adding a delay. The general delay/filtering tradeoff is also discussed in
[Holters, DAFx 2019](https://www.dafx.de/paper-archive/2019/DAFx2019_paper_4.pdf).

Do not use this unit as an emergency transparent limiter, claim alias-free output, or insert it
into a feedback circuit without analyzing the added response. Oversampling can be combined with
it, but the existing oversampler's integer `innerDelay` cannot represent its half-sample delay;
product-level compensation and quality measurements are still required. This slice does not change
existing models, presets, state schemas, adapters or host latency reporting.

## Quality experiment and regression criteria

`dsp_adaa_clipper_alias_reduction_table` uses 32,768 coherent samples at 48 kHz, tone bins
683/2731/5461 (about 1/4/8 kHz), and drive 2/4. It sums FFT power outside intended odd harmonics
below Nyquist, normalized to each output's own fundamental. This measures non-harmonic alias
energy, not total waveform error; aliases coincident with intended harmonics are excluded. Seeded
history avoids startup discontinuities. No window is needed for these periodic fixtures.

The initial hypothesis was >=6 dB reduction in every case. Hard clipping passed; SoftCubic at about
1 kHz achieved 5.89 dB and 5.44 dB, so that hypothesis was rejected for cubic. The unchanged exact
first-order algorithm remains useful with a disclosed lower bound. Regression floors are 6 dB for
hard and 5 dB for cubic on these fixtures, not universal quality guarantees. The first failed run and the
final measured rows are recorded with the research data.
A matched oversampling comparison is now available in [OVERSAMPLED_WAVESHAPING.md](OVERSAMPLED_WAVESHAPING.md).
Higher-order kernels and compensated host integration remain future experiments.

Independent tests integrate the linearly reconstructed signal with 8,192 midpoint samples (absolute
tolerance 8e-8), check joins and adjacent representable inputs, DC, extreme inputs, non-finite
recovery, impulse response, zero calls, in-place operation and bit-identical block partitions.
The unit is instantiated in processor conformance for both curves, including state/reset, layouts,
automation, bypass and realtime checks. Clang checks an annotated caller of the templated tick.
The SDK leg's `--examples` group compiles and runs both sample types/curves through installed headers.

## Reproduce measurements

The recorded [research results](../benchmarks/research/adaa-2026-09-11/README.md) include raw CPU JSON,
48 spectral rows and source hashes. Across the selected fixtures, hard clipping reduced the metric
by 6.92–17.38 dB and cubic by 5.44–20.21 dB. Release medians ranged from 1.43 to 2.56 ns/sample on the
tested i9-14900HX, depending on compiler, curve and type; the memoryless baselines were cheaper.
These results do not establish a universal quality bound, deadline guarantee or framework ranking.

The review of 2026-09-14 re-ran the four Windows build/test legs, AddressSanitizer, the ODR audit and
the SDK leg; STATE.md records the counts. No native Mac or DAW validation is claimed.

Run `keel_dsp_tests` for the numerical/spectral table. Build with `KEEL_BUILD_BENCHMARKS=ON` and run
`keel_dsp_bench --filter adaa --json adaa.json --min-seconds 0.25`, then
`keel_dsp_bench --filter memoryless --json memoryless.json --min-seconds 0.25` in Release.
The six benchmark cases process 512 samples, a coherent 11-cycle tone at drive 4. Every output is
consumed; timings include this common overhead. Record compiler, CPU, pinning and configuration.
The memoryless comparison establishes the CPU cost of antialiasing, not equivalent audio quality.
Guarded tests supply allocation evidence; Release benchmark allocation fields are unavailable.

The subsequent M61 slice adds [prepared custom curves](PIECEWISE_WAVESHAPING.md):
`PiecewiseCurve` and `AdaaWaveshaper<float/double>` integrate continuous linear transfers,
with measured numerical/alias/CPU gates and an installed curve-file renderer. The specialized
analytic clipper remains unchanged. Generic integrated tables, rounded polynomial corners and
higher-order kernels remain research.

See [CAPABILITY_BACKLOG.md](CAPABILITY_BACKLOG.md) for subsequent nonlinear/circuit research and
[ADR-0030](adr/0030-antialiased-clipping.md) for the scope decision.
