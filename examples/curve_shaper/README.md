# User-defined antialiased waveshaper

An installed-SDK example of `dsp::PiecewiseCurve`, `dsp::CubicCurve` and `dsp::AdaaWaveshaper`: it
renders a WAVE file through a transfer curve read from a text file. Copy it outside the checkout and
build it from a Windows x64 developer shell:

```powershell
cmake -S . -B build -G "Ninja Multi-Config" -DCMAKE_PREFIX_PATH="C:/path/to/Keel SDK" -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl
cmake --build build --config Release
./build/Release/keel-curve-shaper.exe input.wav shaped.wav fold.txt 4 512
```

## Arguments

`keel-curve-shaper INPUT.wav NEW-OUTPUT.wav CURVE.txt [drive] [block] [linear|cubic] [factor] [adaa|memoryless]`

| Argument | Values | Default |
|---|---|---|
| drive | 0..64, a gain applied before the curve | 1 |
| block | 1..4096 frames per processing call | 512 |
| interpolation | `linear`, or `cubic` for a C1 shape-preserving cubic through the same points | `linear` |
| factor | oversampling: `1`, `2` or `4` | `1` |
| method | `adaa` (first-order antiderivative antialiasing) or `memoryless` | `adaa` |

Exit codes: 0 rendered; 2 invalid arguments; 3 the output file exists, which is never overwritten;
4 a curve, input, source sample or output that could not be used.

## Curves

A curve file holds only whitespace-separated input/output pairs, no headers or comments, at most
4096 bytes. A curve has 2..64 strictly increasing input coordinates in [-64, 64], adjacent spacing at
least 1e-9, and output values in [-16, 16]. Values interpolate linearly between points and stay
constant beyond the endpoints. Cubic mode uses weighted harmonic interior slopes and zero endpoint
slopes, joining the constant tails smoothly without overshooting a segment; it changes the transfer
between points, and second derivatives can jump. The supplied five-point `fold.txt` folds the signal;
the two rows `-1 -1` and `1 1` give hard clipping, or soft cubic clipping in cubic mode. Decreasing
outputs, asymmetry and DC offsets are allowed; invalid, duplicate, out-of-order or non-finite points
are rejected.

## What the output is

Input is nonempty mono or stereo strict RIFF/WAVE at 8..192 kHz; output is float32 at the input's
rate, channel count and frame count, buffered up to 256 MiB for the writer. Drive and shaping use
double arithmetic. Non-finite source samples are rejected. No normalisation or limiter is applied:
a curve may exceed unity or emit DC. Every file operation happens offline.

First-order ADAA averages the curve between consecutive inputs, which reduces measured aliasing but
does not remove it, and for a linear curve is a half-sample delay plus high-frequency attenuation.
Each run prints its nominal delay; nothing is trimmed:

| Factor | memoryless | adaa |
|---|---|---|
| 1x | 0 samples | 0.5 |
| 2x | 31 | 31.25 |
| 4x | 47 | 47.125 |

At 2x and 4x, source samples must be finite with magnitude at most 64. Renders with blocks of 31 and
512 frames are byte-identical.

## In a product

Include `<keel/dsp/adaa_waveshaper.hpp>` and link `keel::dsp`. Keep a `PiecewiseCurve` or
`CubicCurve` immutable and alive while any `AdaaWaveshaper<float or double, Curve>` borrows it, and
stop every borrower before re-preparing or destroying it. One waveshaper keeps one channel's history.

`shaping_path.hpp` composes `Oversampler` and `AdaaWaveshaper` for this example. It is experimental,
not framework API: it prepares bounded scratch on the control side, then serves one audio owner with
independent histories for up to two channels, a 4096-frame maximum block, validation of each call
before any state advances, and exact in-place processing. It has no fractional-latency contract with
a host. Its tests build in the framework's tree (`keel_curve_shaper_tests`).

The source guides `docs/NONLINEAR_DSP.md`, `docs/PIECEWISE_WAVESHAPING.md`,
`docs/CUBIC_WAVESHAPING.md` and `docs/OVERSAMPLED_WAVESHAPING.md`, and ADR-0036, 0037 and 0038,
describe the numerical design, the measurements and the limits.
