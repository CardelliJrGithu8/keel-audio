# Combining oversampling and antiderivative antialiasing

KEEL's installed curve renderer now compares six processing modes through the same
linear or cubic curve: 1x/2x/4x, each with memoryless shaping or first-order ADAA.
`examples/curve_shaper/shaping_path.hpp` composes the existing `Oversampler` and
`AdaaWaveshaper` units, with bounded preparation and processing. It is an example
class, not a new stable public DSP API. Existing DSP algorithms and their public
signatures remain unchanged in this slice.

```powershell
# Copy the installed share/keel/examples/curve_shaper directory and build it first.
./build/Release/keel-curve-shaper.exe input.wav direct.wav fold.txt 4 512 cubic 1 memoryless
./build/Release/keel-curve-shaper.exe input.wav os4.wav fold.txt 4 512 cubic 4 memoryless
./build/Release/keel-curve-shaper.exe input.wav combined4.wav fold.txt 4 512 cubic 4 adaa
```

The final arguments are interpolation, oversampling factor and antialiasing method.
Defaults remain `linear 1 adaa`; previous command lines retain their exact arithmetic.
The installed example's [README](../examples/curve_shaper/README.md) documents file
format, frame budget and error behavior. [Cubic](CUBIC_WAVESHAPING.md) and
[linear](PIECEWISE_WAVESHAPING.md) guides define the transfer curves.

## Composition and bounds

The signal path is upsample, apply drive and the curve at the inner rate, then
downsample. Applying the curve after decimation defeats this antialiasing mechanism.
The existing 63-tap, beta-9 half-band cascade is used at both 2x and 4x. Its filters
process float samples; drive and curve calculations use double. (Since 2026-12-10 the
cascade also runs in double, `dsp::OversamplerDouble`, and at 8x - docs/DSP_DESIGN.md
section 7. This example keeps the float cascade and refuses 8x: it is measured at 1, 2 and 4.) The 1x branch keeps
the previous direct double calculation without passing through a resampling buffer.

`ShapingPath<Curve>::prepare` accepts an immutable prepared `PiecewiseCurve` or
`CubicCurve`, 1..2 channels, factor 1/2/4 and a maximum block size of 1..4096. The
optional Boolean selects ADAA (default true). Invalid configuration or scratch
allocation failure preserves the old setup; internal oversampler allocations follow
that existing class's allocation-failure policy. Preparing or destroying a path,
changing its mode/factor, or changing/destroying its curve requires stopped readers.
The path is noncopyable/nonmovable and the curve must outlive it.

`process(channel, input, output, frames, drive)` returns false for invalid calls,
without changing that channel's state or output. It validates the whole input call
before processing. Drive is finite in [0,64]; input is finite, and at 2x/4x its
magnitude must not exceed 64. This restriction prevents float FIR overflow without
silently clipping source data. At 1x all finite float input values remain supported.
The offline CLI aborts on invalid input before creating its output file.

Zero frames is a successful no-op, including null pointers. Buffers must be disjoint
or exactly in-place; partial overlap is unsupported. Independent channel histories
share one scratch buffer, so the entire path has one audio owner and channels must
not process concurrently. Drive is constant per call, with no smoothing: a caller
automating drive must define sample timing instead of relying on host block sizes.
`reset()` clears FIR, padding and ADAA histories. Processing and reset allocate
nothing; the tested processing path has no locks, file I/O or transcendental calls.

The inner scratch capacity is at most 64 KiB. The oversampler has its own bounded
intermediate buffers and FIR histories, allocated during preparation. No unbounded
streaming buffer or work queue is added. Repreparation temporarily owns both old and
new buffers on Control.

## Frequency response, delay and output peaks

For a locally linear transfer, ADAA adds the factor
`exp(-j*w/(2*factor))*cos(w/(2*factor))` relative to oversampling alone, where `w`
is the angular frequency in outer samples. Oversampling reduces ADAA's audible-band
droop but adds FIR delay and its own transition band.

| Factor | Memoryless nominal delay | ADAA nominal delay | Measured linear ADAA gain near 20 kHz, 48 kHz rate |
|---|---:|---:|---:|
| 1x | 0 | 0.5 samples | -11.739040 dB |
| 2x | 31 | 31.25 samples | -2.025125 dB |
| 4x | 47 | 47.125 samples | -0.488228 dB |

The program reports these nominal outer-sample delays. They are linearized group
delays, not transparent delays or integer host-compensation values. Passing ADAA's
half sample as an integer `Oversampler::innerDelay` would misrepresent it. A future
host-facing wrapper needs an explicit fractional compensation and bypass policy;
the present example does not set one. Existing graph oversample groups are unchanged.

Downsampling can ring above the transfer's extrema. On this experiment's [-1,1]
curves, peak output reached 1.301020145. The renderer applies no final limiter or
normalization. It preserves input rate and frame count, so startup delay remains
and FIR tails are truncated. Timing and level must be matched for listening tests.
DC-producing curves remain DC-producing; this is not a DC blocker or feedback fix.

## Research and validation

The [predeclared experiment](../benchmarks/research/oversampling-2026-09-12/EXPERIMENT.md)
compares four transfers, three coherent frequencies and two drives in all six modes.
One complete periodic warmup precedes each measured period, filling the FIR, padding
and ADAA histories. Alias power is normalized to each output's own fundamental; DC
and aliases coinciding with intended odd harmonics are excluded. Fundamental
amplitude and peak are recorded to expose level changes. This is not total waveform
error or a perceptual ranking.

Measured 4x ADAA reductions are 14.350290–66.815537 dB relative to the same
1x memoryless transfer, passing the declared >=12 dB fixture gate. Against 4x
oversampling alone, improvement is 0.244484–25.077596 dB on this grid. Some gains
are small; no universal advantage, all-input guarantee or default-mode change follows.

The five new DSP cases cover dense full-FIR reference equivalence, periodic spectral
measurements, absolute phase and relative frequency response, block replay, channel
isolation, reset and transactional rejection. A deliberate variant that shapes
after decimation fails 6895 reference assertions. Restoring the composition passes.
These tests build in the tree as `keel_curve_shaper_tests`, owned by the example rather than
the framework's DSP suite. The composition has no processor-conformance fixture: it reports no
latency to a host, so it cannot pass one honestly.

Primary context: [Parker, Zavalishin and Le Bivic, DAFx 2016](https://www.dafx.de/paper-archive/details.php?id=vem_XXF5qBbfiWOH2RVVAA)
describes antialiasing through continuous-time convolution and its combination with
oversampling. [Holters, DAFx 2022](https://www.dafx.de/paper-archive/details/ipdAiRl7vCBKH-p3HY6_IQ)
reports a negative comparison of another method against oversampled ADAA. KEEL's
measurements independently test its own filters and curves; no paper implementation
or new dependency is used. Decision: [ADR-0038](adr/0038-measured-oversampled-shaping-composition.md).


Raw tables, CPU measurements, compiler/configuration results and limits are in the
[research record](../benchmarks/research/oversampling-2026-09-12/README.md). Codex's follow-up
research on integer-delay compensation and on transitions between modes failed its own promotion
gates and is kept on branch `archive/codex-2026-09-12`. A general public wrapper still needs a
fractional-latency contract with hosts, and a live mode switch needs a design of its own. Native Mac/Linux and real-DAW
acceptance remain outside the Windows-only evidence.
