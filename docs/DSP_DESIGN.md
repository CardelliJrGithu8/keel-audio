# DSP design

How the `dsp` module is built and verified: the conventions every unit follows, the design of the
units added for the reference pipeline (ROADMAP M3), the numbers they were measured to, and what
those numbers mean for products. Companion to docs/ARCHITECTURE.md section 4 (`dsp`) and to
docs/REALTIME_SAFETY.md. Every figure in this document comes from a test or a benchmark in the
tree; the file and test name are given next to each one so a reader can re-run it.

## 1. Conventions

**Unit shape.** A unit is a value type with `set(...)`/`configure(...)` for coefficients,
`reset()` for state, and `tick()` (one sample) plus `process(out, frames)` (a run). Coefficient
setters may cost one transcendental; `tick()` costs no libm call, no branch on data-dependent
NaNs, no allocation and no lock (RS-1..RS-4). Units that need memory take a `base::NonRealtime`
token where they allocate, in the constructor (`dsp::Fft`, `dsp::SincTable`) or in a `prepare` or
`allocate` call (`dsp::DelayLine`, the dynamics units), and never allocate afterwards.

**Sample-rate bounds (2026-09-17, paid for by COLLISION).** A unit whose design is only valid over a
range of rates - an analysis unit with fixed band geometry, a table built for a rate span - declares that range
in its header and clamps or degrades outside it. It must not make a *model* refuse to configure: the CLAP and
VST3 validators configure a plug-in from about 1 kHz to 1.2 MHz (the exact lists, read from the tools, are in
docs/PLUGIN_FORMATS.md section 3), and a model whose `activate` fails at those rates fails validation over rates
nobody mixes at. The rule a product writes down is "configure anyway, degrade
the analysis": accept whatever rate the host offers, and run the rate-bounded part only where it is meaningful,
passing audio through unchanged elsewhere. COLLISION met this with the shared kick detector's 8 kHz to 768 kHz
bound and fixed it that way (two validator failures, neither of them about the unit's audio).

**Precision.** Audio and state are `float`. Phase accumulators, sample positions and coefficient
design are `double` so that hour-long renders keep their pitch and coefficients are rounded once
(`SvfCoefficients::make`, `BiquadCoefficients::*`, `PolyBlepOscillator`).

**Linear interpolation at finite extremes (2026-10-08).** `interp::Linear` returns the selected
tap directly at exact float fractions 0 and 1, including signed zero. A double position whose
fraction rounds to float 1 follows that rule too. The existing valid-buffer preconditions still
apply to both taps. Strict interior reads retain `y0 + frac * (y1 - y0)` except when finite taps
have strictly opposite signs and either magnitude exceeds `FLT_MAX / 2`. That conservative
overflow boundary selects double weighted terms and one float conversion, avoiding the float
delta altogether. The positive weights sum to one; opposite-sign terms cannot amplify each
other, and the finite representable taps bound the result. This is a finite-range repair, not
a promise of universally correctly rounded interpolation or sanitization of nonfinite samples.
Invalid fractions and nonfinite interior samples keep their prior arithmetic.

Endpoint-only repair was rejected because fractional reads still overflow; widening every
read was rejected because it changes ordinary-audio rounding without a demonstrated need.
The native `linear_limits_test.cpp` compares ordinary interior bits with the old expression,
uses independent exact-rational vectors and analytic boundary controls, brackets runtime FP
flags, and executes actual Linear DelayLine reads under different partitions and the RT guard.
These bounds do not extend to Hermite/Sinc policies. Qualification and retained negative
results are recorded separately in `Evidence/linear-endpoints-20261008` in the main checkout.

**Determinism (ARCHITECTURE section 16).** Two rules make renders bit-identical for every block
plan (RS-12b) and in every render mode:

1. State advances one sample per frame and never looks at the block size.
2. Anything that reads a control-rate value reads it on the absolute control grid only.
   `Block::forEachSegment` also starts a segment at every block boundary and at every event
   frame; sampling a lane there would read the ramp between two ticks at a plan-dependent frame.
   The reference chain does `if (isControlTick(position + segment.start)) applyControls(...)`;
   per-sample consumers use `Lane::render` or `Lane::at`, which are plan-independent by
   construction (ADR-0007).

Randomness is a pure function of the absolute sample position (`dsp::WhiteNoise::at(position)`,
`Rng::derive(seed, stream, position, purpose)`), never a shared generator.

**Denormals.** `rt::DenormalGuard` sets flush-to-zero on the audio thread. Every recursive filter also
adds `dsp::kAntiDenormal` (1e-15, about -300 dB) to its input, never to its state (`filters.hpp`), so
its state stays out of the subnormal range with the guard or without it. The offset this leaves on the
output is removed by any high-pass. Delays add nothing of their own. The same code gives the same
numbers under the guard on every toolchain (the clang-cl `-fdenormal-fp-math` flag was removed for
this reason, see STATE.md review log). Until 2026-10-03 this paragraph said filters added no trap of
their own; the DSP library's review found it disagreeing with `filters.hpp`. Two units clamp state
themselves, each documented where it does so:
the DC blocker passes its state through `flushDenormal`, which zeroes only subnormal values and so
changes nothing under the guard, and `LoudnessMeter` zeroes K-weighting states below 1e-100 (about
-2000 dBFS) once per 100 ms hop, so that silence reads negative infinity in offline analysis that runs
without the guard (LOUDNESS_METERING.md §4.3).

**Smoothing.** The 99 % convention (D-026): an exponential smoother with `seconds` reaches 99 %
of a step in that time. The parameter pipeline steps smoothers once per control tick and ramps
linearly from where the lane is to each tick's value, which it reaches at the next tick, so a
smoothed lane never steps and a `Smoothing::Linear` parameter of `T` seconds reaches its target
exactly `T` after the tick that applied the change (verified in
`examples/reference_chain/tests/reference_chain_test.cpp`, `reference_chain_gain_ramps_are_sample_accurate`).
Until 2026-09-30 the value stepped at the tick and arrived one interval early; ADR-0007's amendment
of that date says why that rule went. Single precision bounds both smoothers' last stretch: a step
under half an ulp of the value rounds back to it, so where one would not move, `ExpSmoother` (K8,
2026-09-30) and `LinearRamp` (2026-10-06, found by the DSP library's review of OR-009) move one ulp
toward the target instead. A linear ramp whose whole change is that small - under N/2 ulps over N
ticks - therefore arrives early, at an ulp a tick, where it used to hold until its last tick and jump.
What value smoothing cannot do: a stepped mapping is never
smoothed, and a switch of structure - a waveform, a filter type, a mode, a routing, a voice count - is
not a value to glide but two signals to cross. Such a switch needs a crossfade in the audio domain, in
the product (keel/ has none to share yet; the review's survey of 2026-09-30 found 14 such switches
across EARTHQUAKE, Spectral Scrambler and the examples without one, STATE.md's review log). And a glide
that belongs to the product's own domain - a pitch glide per voice, COLLISION's ducking depth - stays
the product's: the Pipeline's Exponential at the same time moves no faster than COLLISION's
per-sample depth glide (`pipeline_test.cpp`, the continuity test's 23 ms case), but it is a value's
smoothing, not a voice's portamento.

**Measurement method.** Spectral tests render tones whose frequency is an exact analysis bin
(`f = k * sampleRate / N`, N = 4096 at 48 kHz) so no window is needed and harmonics land on
integer bins with no leakage; levels are read from `dsp::RealFft`. Thresholds are derived from
theory with a stated margin, never tuned to make a test pass; where the theory has a known
approximation (the polyBLEP kernel) the test checks the approximation's own prediction.

## 2. Oscillator: polynomial band-limited steps

`dsp::PolyBlepOscillator` (keel/dsp/include/keel/dsp/oscillator.hpp) produces sine, saw, pulse
(variable width) and triangle. The phase is a double in [0, 1) advanced by `hz / sampleRate`;
the sine uses `dsp::fastSin` (|error| <= 1e-5). The other three waves are the naive shapes plus
a correction at each discontinuity.

**The correction.** Let b be the cubic B-spline (support [-2, 2] samples, unit area) and H its
integral, a smooth step from 0 to 1. The residual r(x) = H(x) - u(x), with x the distance in
samples from the edge, is what a naive step lacks:

| x in         | r(x)                              |
|--------------|-----------------------------------|
| [-2, -1]     | (x + 2)^4 / 24                    |
| [-1, 0]      | 1/2 + 2x/3 - x^3/3 - x^4/8        |
| [0, 1]       | -1/2 + 2x/3 - x^3/3 + x^4/8       |
| [1, 2]       | -(2 - x)^4 / 24                   |

r is continuous, odd and integrates to zero; its integral R (with R(-2) = 0) corrects a slope
discontinuity of one unit per sample, which is what the triangle's two corners need
(polyBLAMP). A saw subtracts 2 r at its wrap, a pulse adds 2 r at phase 0 and subtracts 2 r at
its width, a triangle adds 8 dt (R(0-corner) - R(half-corner)). Each edge touches four samples,
two before it (the oscillator knows an edge is coming from its phase) and two after.

**What it buys and what it costs.** The corrected wave is the ideal wave convolved with b, so
its spectrum is the ideal spectrum times sinc^4(f / sampleRate). That single fact predicts both
the alias rejection and the in-band droop:

| Quantity (48 kHz)                              | Measured                        | Predicted by sinc^4 |
|------------------------------------------------|---------------------------------|---------------------|
| Saw 996 Hz, worst alias vs fundamental         | -45.0 dB (naive -28.0 dB)       | within 2 dB         |
| Saw 2004 Hz                                    | -37.2 dB (naive -21.6 dB)       | within 2 dB         |
| Saw 3996 Hz                                    | -38.7 dB (naive -16.9 dB)       | within 2 dB         |
| Saw 8004 Hz                                    | -23.6 dB (naive -9.5 dB)        | within 2 dB         |
| Harmonic levels of a 375 Hz saw to 12 kHz      | < 0.15 dB from 1/k * sinc^4     |                     |
| Same, through the reference chain              | 0.031 dB                        |                     |
| In-band droop at 6 kHz / 12 kHz / 20 kHz       | -0.9 dB / -3.6 dB / -10.6 dB    | exact               |
| Square: even harmonics; triangle: 3rd harmonic | < -50 dB; -19.1 dB (1/9)        |                     |
| Sine: worst overtone                           | < -80 dB                        |                     |

Tests: keel/dsp/tests/oscillator_test.cpp (`dsp_polyblep_*`). The alias test asserts three
things: the naive saw aliases badly (> -35 dB), the correction buys at least 12 dB, and the
corrected level lands within 2 dB of the sinc^4 prediction, which is the strongest statement
the method supports. Above sampleRate / 4 the four-sample windows of successive edges overlap
and the wave degrades gracefully (the branch order keeps every sample corrected once).

**The signed increment (2026-09-19).** `setIncrement(turnsPerSample)` sets the phase advance
directly and accepts a negative one, which runs the phase backwards: through-zero FM, and phase
modulation whose modulator falls faster than the carrier rises. It is clamped to just under half
a turn per sample, the limit `set()` applies at Nyquist. The residual uses the increment's
magnitude in every waveform, and that is exact rather than approximate: reversing time flips both
the sign of a step and the side of the edge a sample is on, and r is odd, so the two flips cancel;
the triangle's corners are a valley and a peak whichever way they are crossed, and R is even.
Measured: a saw, pulse or triangle run backwards has the forward wave's magnitude spectrum bin for
bin (worst difference 0.0001 dB over everything above -80 dB), harmonics and aliases alike.

It exists because of what it does to phase modulation. High Wired Nerves' modulator (their D-043)
reset the phase either side of each tick, so the residual was computed from the carrier's
increment while the phase really moved at the carrier's plus the modulator's slope. With the
effective increment handed to the oscillator, the residual sees the true rate. Measured on a
440 Hz saw modulated at 141 Hz, alias energy relative to the components (the two sit on bins that
share a factor of 3 in a length that does not, so every alias lands off the lattice):

| PM index (turns) | Residual from the carrier | Residual from the effective increment | No residual |
|------------------|---------------------------|---------------------------------------|-------------|
| 0                | -45.4 dB                  | -45.4 dB (bit-identical)              | -19.9 dB    |
| 0.3827 (their first Bessel null) | -34.0 dB  | -45.5 dB                              | -19.9 dB    |
| 2 (the phase runs backwards part of each cycle) | -20.2 dB | -41.1 dB                   | -15.7 dB    |

At their depth the effective increment is worth 11.5 dB and leaves the modulated wave as clean as
an unmodulated one; at a hard depth the carrier's residual is within 5 dB of no residual at all.
The lane kernels (`OscillatorLanes`) take non-negative increments only.

**Decision record.** Three options were measured or derived:

- A. Two-sample polyBLEP (linear B-spline). Droop sinc^2 (-0.45 dB at 6 kHz), worst alias
  -27.8 dB at 3996 Hz. Cheapest; the rejection is not enough for a reference.
- B. Four-sample polyBLEP (cubic B-spline). Droop sinc^4 (-0.9 dB at 6 kHz), worst alias
  -38.7 dB at 3996 Hz, 11 dB better than A for two more polynomial evaluations per edge.
  **Chosen** for v0: exact theory, no tables, and every number above is a closed form.
- C. minBLEP or windowed-sinc BLEP tables. Flat in band and 60 to 80 dB of rejection, at the
  cost of a table, an interpolation and history per voice. This is the M9 (synthesis engine)
  path; it will sit behind the same `Waveform` interface and the same tests, with the sinc^4
  model replaced by the table's own response.

Products that need a flat top octave before M9 can run the oscillator inside a 2x oversample
group (section 7), which halves the droop in dB and moves the aliases 6 dB further down.

## 3. Noise

`dsp::WhiteNoise` (keel/dsp/include/keel/dsp/noise.hpp) returns
`Rng::bipolar(Rng::derive(seed, stream, position, kPurpose))`, uniform on [-1, 1) (mean 0,
RMS 1/sqrt(3) = 0.577, measured to 1 %). `at(position)` is pure; `tick()` reads the internal
position and advances it; `seek(position)` moves it. Two generators with the same seed and
stream agree at every position, so voices and threads never share a generator, and a render
under any block plan matches a single-call render bit for bit (keel/dsp/tests/noise_test.cpp).
Pink and other coloured noises are built on top of it (M9).

## 4. Filters

Ported from Substrate (ADR-0017) and unchanged in design:

- `OnePole`: y += g (x - y), g from a cutoff in Hz.
- `BiquadCoefficients` (low, high, band, notch, allpass, peaking, shelves) with `Biquad`
  (transposed direct form II, float state).
- `Svf`: the trapezoidal (topology-preserving) state-variable filter with `lp`, `bp`, `hp`
  outputs, cutoff clamped to `kMaxCutoffRatio * sampleRate`, Q to [kMinQ, kMaxQ], one `tan()`
  per `set()`. Its magnitude response is exactly the bilinear transform of the analog prototype
  with the cutoff prewarped: H(s) with s = j tan(pi f / fs) / tan(pi fc / fs), H_lp = 1 / D,
  H_bp = s / D, H_hp = s^2 / D, D = s^2 + s / Q + 1. Ten probes through the reference chain
  (three modes, 187 Hz to 6 kHz, fc = 1 kHz, Q = 2) agree with that formula to the third
  decimal of a dB (bound 0.1 dB; `reference_chain_filter_responses_match_the_analytic_transfer_functions`).
- `DcBlocker`: first-order high-pass at 10 Hz by default (`kDefaultDcBlockerHz`; this line said 5 Hz
  until 2026-10-03, when the DSP library's review found it disagreeing with the code).

Coefficients are recomputed at control ticks (one `tan()` per 32 frames in the reference chain),
never per sample; the state is float and the coefficients are designed in double.

## 5. FFT

`dsp::Fft` (complex) and `dsp::RealFft` (N real samples to N/2 + 1 bins and back). Forward uses
e^{-2 pi i k n / N} without scaling; inverse scales by 1/N. Sizes are powers of two, at least 2
(complex) or 4 (real); asserted. Construction allocates; the transforms do not and run inside a
realtime probe in the tests. A plan is immutable after construction and may serve any number of
threads; `RealFft` owns scratch and belongs to one thread at a time.

Since M12 (ADR-0019) the complex transform is decimation in time over bit-reversed data with two
radix-2 stages fused per pass (the first pass, lengths 2 and 4, has trivial twiddles; a lone
radix-2 stage closes an odd stage count), and the butterflies are vector kernels compiled once
per instruction-set target (`keel/dsp/src/kernels/fft_kernels.cpp`, `simd::swapPairs` for the
complex multiply on interleaved data, twiddles stored duplicated per lane pair). The real
transform runs the half-size complex transform over (even, odd) sample pairs and splits the
result into the Hermitian half; the split and the first pass are scalar for now. Accuracy against
a direct double-precision DFT: below 1e-4 * N absolute for every size 2..1024 and at 2048 on
every compiled target (random input in [-0.5, 0.5]); the real transform matches the complex one
within 2e-5 * N up to 8192; round trips below 1e-5 (keel/dsp/tests/fft_test.cpp). Cost: see
docs/BENCHMARKS.md (`dsp_real_fft_*`, `dsp_complex_fft_1024`); the M3 radix-2 version took
6.5 µs for 1024 real points, this one 1.4 µs (Release, MSVC, AVX2).

## 6. The reference chain

`examples/reference_chain` is a `processor::Model` in the shape products will take: oscillator
-> gain -> state-variable filter -> every output channel, six parameters through the ADR-0007
pipeline (waveform, frequency, gain in dB, cutoff, resonance, filter mode), one output bus
(stereo or mono), no notes. It exists to prove framework rules on product-shaped code, and it
is registered with `keel-render` as `keel.ReferenceChain`
(examples/reference_chain/scenarios/sweep.json renders a four-second sweep under a random block
plan). Its tests are the acceptance criteria of M3:

| Rule                                            | Test                                                        | Result                       |
|-------------------------------------------------|-------------------------------------------------------------|------------------------------|
| Harmonic levels against theory                  | `reference_chain_saw_harmonics_match_theory_through_the_host` | 0.031 dB worst, k <= 32     |
| Filter response against the transfer function   | `reference_chain_filter_responses_match_the_analytic_transfer_functions` | 0.001 dB, 10 probes |
| Sample-accurate gain ramps                      | `reference_chain_gain_ramps_are_sample_accurate`            | 9.8e-7 worst sample error    |
| Block-partition independence (RS-12b)           | `reference_chain_output_is_independent_of_the_block_plan_and_the_render_mode` | bit-identical for fixed(1), fixed(37), a sequence with zero-length calls, random, pathological |
| Realtime vs offline bit identity                | same test                                                   | bit-identical                |
| Realtime safety (RS-1..RS-4)                    | same test, Guarded build                                    | 0 violations, 0 allocations  |
| Alias rejection above the fold                  | `dsp_polyblep_rejects_aliases_that_a_naive_saw_lets_through` | table in section 2          |

The ramp test pins the pipeline's timing: an automation point at frame 20005 with a 32-frame
control interval starts changing the output at frame 20032, the first tick at or after the
point, and the lane then runs linearly in dB (the gain mapping is linear in dB, so the
normalized ramp is a dB ramp) reaching -12 dB 448 frames later, one interval before the 10 ms
(480 frame) smoothing time.

The first version of the chain read its control lanes at every segment start and failed the
partition test on the second sample of a one-frame plan. That failure is the reason rule 2 of
section 1 is written down.

## 7. Half-band resampling and oversample groups

`dsp::HalfBandUpsampler`, `dsp::HalfBandDownsampler` and `dsp::Oversampler`
(keel/dsp/include/keel/dsp/halfband.hpp) resample by two, and by cascades of two. A half-band
low-pass with N = 4k - 1 taps has a centre tap of exactly 1/2 and zeros at every other even
offset, so an interpolator or decimator pays only the k side taps per output pair; the straight
polyphase branch is a delay. The prototype is a Kaiser-windowed sinc (default 63 taps, beta 9);
the side taps are scaled so both sides sum to exactly 1/2, which pins the DC gain to 1 and
leaves the passband droop a property of the window. Group delay is (N - 1) / 2 samples at the
higher rate in each direction, so a round trip costs (N - 1) / 2 frames at the lower rate; the
cascade in `Oversampler` (2x, 4x or 8x) adds a padding delay of up to `factor - 1` inner samples so
that its total latency, including any delay the caller places between `up()` and `down()`, is a
whole number of outer frames.

**Double precision, 8x and the design report** (2026-12-10, KR-02 of the Electrical Abstractions
work, whose circuit solvers run in double). Every class is a template on the sample type:
`BasicOversampler<double>` (alias `OversamplerDouble`), `BasicHalfBandUpsampler<double>` and
`BasicHalfBandDownsampler<double>` keep their taps (`HalfBandDesign::sideExact`, the prototype scaled
once in double), histories and arithmetic in double. The plain names are the float instantiations
and compute exactly what they did before: the same bytes on MSVC and clang-cl for every float class,
checked against the previous header over 1 068 464 bytes of output. A third stage gives 8x. `report(edge)`
returns, from the taps the sample type multiplies by, the round trip's largest passband deviation over
[0, edge·fs], the smallest rejection of the bands whose images and aliases land there, and the
latency; `HalfBandDesign::gain<Sample>(cycles)` is the response it is computed from.

Measured (keel/dsp/tests/oversampler_precision_test.cpp):

| Quantity | Measured |
|---|---|
| Double path against the cascade computed as plain filtering in double, 2x / 4x / 8x | within 2.8e-16 / 3.3e-16 / 3.9e-16 (about -310 dBFS) |
| Float path against the same, from its own taps | within 7.3e-8 to 1.2e-7 (-138 to -143 dBFS) |
| Round-trip latency at 8x, 31 / 63 / 127 taps | 27 / 55 / 111 outer frames (padding 6) |
| Report against the running cascade: round-trip gain of tones at 0.05 to 0.3999 fs (8x, double) | equal to 1e-6 dB |
| Report against a measured image at 0.305 of the stage rate | 90.16 dB measured, 90.16 dB from the gains; reported minimum 89.44 dB |
| Report at edge 0.4 fs, 63 taps, beta 9: ripple 2x / 4x / 8x; rejection | 5.9e-4 / 5.3e-4 / 6.2e-4 dB; 89.44 dB at every factor |
| The same for 31 taps; for 127 taps | 0.96 dB, 25.35 dB; 1.8e-4 to 2.0e-4 dB, 99.55 dB |

Every factor above 1 reports stage 0's rejection, because the deeper stages' bands lie inside its
band. Graph oversample groups still take 2 or 4 (`graph::OversampleGroup` validates that itself); the
8x factor is for a unit's own cascade.

Measured (keel/dsp/tests/halfband_test.cpp, 48 kHz reference rates, 63 taps, beta 9):

| Quantity                                             | Measured                    | Test bound     |
|------------------------------------------------------|-----------------------------|----------------|
| Interpolator passband droop, 0.05 to 0.40 fs         | < 0.001 dB                  | 0.01 / 0.05 dB |
| Interpolator image rejection, 0.05 to 0.35 fs        | 103.7 to 115.9 dB           | >= 90 dB       |
| Interpolator image rejection at 0.40 fs              | 93.6 dB                     | >= 80 dB       |
| Decimator alias rejection (tone at 0.75 fs)          | 104.4 dB                    | >= 80 dB       |
| Decimator in-band gain (0.2 fs)                      | 0.000 dB                    | 0.01 dB        |
| Up/down round trip of a 0.2 fs tone, worst error     | 3.0e-6                      | 2e-3           |
| Round-trip latency, 2x / 4x                          | 31 / 47 outer frames, exact |                |

The oscillator's droop and the resampler's are different things: the polyBLEP kernel shapes
harmonics of a wave, the half-band shapes everything crossing a group boundary; both are flat to
0.4 fs and both are documented with their numbers rather than assumed.

**Oversample groups** (`graph::OversampleGroup`, ADR-0008 step 7). A set of nodes runs at 2x or
4x inside a nested plan; every boundary crossing goes through an `Oversampler`, the group node
reports the cascade's round trip plus the inner plan's latency padded to whole outer frames, and
the group's identity keys the adoption of its resampler histories while inner nodes keep their
own. Measured on a tanh waveshaper (drive 4) fed a tone at 0.244 fs, where every harmonic of the
shaped signal lies above the fold so all energy outside the fundamental's bin is aliasing:

| Configuration | Aliasing relative to the fundamental |
|---------------|--------------------------------------|
| 1x            | -11.0 dB                             |
| 2x group      | -26.6 dB                             |
| 4x group      | -56.1 dB                             |

The 4x residual is the 13th harmonic, which folds inside the inner band into the second
decimator's transition region; a longer prototype for the outer stage would push it further
down. Limits of the first version, recorded in the Patch header: a node belongs to at most one
group, feedback edges may not cross a boundary, a group's outputs take the channel count of its
first input, and parameter lanes inside a group are block-constant (the value at the block's
first frame) until the lane geometry can be rescaled to the inner rate.

**Runtime bypass** (`PatchNode::bypassParam`). A parameter lane (1 = bypassed) crossfades the
node's dry input with its wet output per sample; when the node reports latency the dry path is
delayed by the same amount through a compensation line, so toggling never moves the signal in
time, and the line's memory is adopted across swaps like any other state. A runtime-bypassable
node never runs in place, because its input must survive its own processing.

### Resampling quality table (M13)

`keel/dsp/tests/resampling_quality_test.cpp` measures the cascades at Kaiser beta 9 over 8192
outer frames: the passband droop up to 0.4 fs relative to 0.05 fs, the upsampler's image
rejection over the passband tones, the downsampler's alias rejection for tones from 0.65 fs
(the stopband) and for a tone at 0.55 fs (inside the half-band transition band, a don't-care
region by construction), and the round-trip latency in outer frames.

| factor | taps | droop to 0.4 fs | images | aliases from 0.65 fs | alias at 0.55 fs | latency |
|---|---|---|---|---|---|---|
| 2x | 31 | 0.48 dB | 25 dB | 46 dB | 13 dB | 15 |
| 2x | 63 (default) | 0.0002 dB | 93 dB | 103 dB | 26 dB | 31 |
| 2x | 127 | 0.0000 dB | 108 dB | 102 dB | 95 dB | 63 |
| 4x | 31 | 0.48 dB | 25 dB | 46 dB | 13 dB | 23 |
| 4x | 63 (default) | 0.0002 dB | 93 dB | 103 dB | 26 dB | 47 |
| 4x | 127 | 0.0000 dB | 108 dB | 102 dB | 95 dB | 95 |

The 4x figures equal the 2x ones for tones below fs because the second stage's transition
band decides them; 127 taps buys a narrow transition band (95 dB even at 0.55 fs) for twice the
latency. The test bounds the default at 0.02 dB, 85 dB and 75 dB.

## 8. Costs

Per-frame costs of the stages and of the whole chain through `processor::Instance` are in
docs/BENCHMARKS.md (`dsp_*` and `reference_chain_*`), measured on the Raptor Lake reference
machine in Release and Guarded builds. The chain's cost is the sum of its stages plus the
pipeline's lane rendering; SIMD dispatch of the oscillator and filter kernels is M4 work
(`simd::Vec`, ARCHITECTURE section 4) and will be measured against these scalar numbers. The half-band
stages and the oversampled waveshaper have their own rows there (`dsp_halfband_*`, `dsp_oversampler_*`,
`graph_shaper_*`).

## 9. Voice lanes (M28)

`dsp::OscillatorLanes<N>` and `dsp::SvfLanes<N>` hold the polyBLEP oscillator's and the state-variable
filter's state for N voices in structure-of-arrays form: a product sets a lane per voice at its control
ticks in scalar code (`set` clamps and designs exactly as `PolyBlepOscillator::set` and `Svf::set`, one
`tan()` per lane per tick) and advances every lane at once from a kernel compiled per instruction-set
target. The lane steps in `dsp/detail/voice_lane_kernels.hpp` (`oscillatorTick<Waveform>`, `svfLowpass`,
eight float lanes with the phases in two double vectors) follow `PolyBlepOscillator::tick`, `fastSin`
and `svfTick` expression for expression, both branches of every residual polynomial computed and one
selected per lane, with no fused multiply-add; so a lane's samples, its phase and its filter state are
the scalar objects' bit for bit on every target, and the framework's determinism rules hold unchanged:
lanes are voices, so the batching changes who computes a voice, never its samples, and a render stays
independent of the block plan and of the worker count. What a batch changes is the order in which a
chunk's voices are summed into the mix (the target's horizontal sum against the scalar loop's voice
order), which is rounding, not signal; a product that needs the scalar order keeps the scalar edition.
The poly synth is the first user (docs/MODULATION.md §5): a chunk of eight voices is one batch, the
kernels live in the product (`examples/poly_synth/src/kernels/voice_kernels.cpp`) because the voice
architecture is the product's, and the lanes and steps are the framework's. Measured: the saw batch kernel renders eight voices through their filters at 1.18 ns per voice-frame (4.85 µs for 8 × 512 frames, against 1.9 + 3.8 ns per frame for the scalar oscillator and SVF stages), and the poly synth at 32 voices takes 60.1 µs per 2 × 512 block against 95.5 µs with the scalar voices (1.9 against 3.0 ns per voice-frame, 0.56 % of the budget), so what remains of the product's cost is control-rate work, the coefficient designs at the ticks and the note bookkeeping, the next lever.

`dsp::AdsrLanes<N>` (M32) is the envelope's edition: structure-of-arrays state for N envelopes that share one
set of times (a modulation source's, one lane per voice). The times, the sustain level and the stage
coefficients are one copy, derived as `Adsr` derives them; the level, attack step, attack count and stage
are per lane, as floats (the counts stay exact far below 2^24 ticks), so the lane step in
`dsp/detail/envelope_lane_kernels.hpp` (`adsrTick`, `adsrTickLanes`) computes every stage of `Adsr::tick`
for all lanes and selects each lane's result by its stage, the stage machine as selects. `tick(lane)` is
the scalar edition and follows `Adsr::tick` expression for expression, so a lane is an `Adsr` with the same
times bit for bit through gates, retriggers and live time changes
(`dsp_adsr_lanes_follow_the_scalar_envelope_bit_for_bit`: eight schedules over five thousand ticks, a zero
attack and a zero sustain among them). The modulation runtime is the first user (docs/MODULATION.md §3).
Measured: 64 voices with 4 envelopes into 16 connections in 0.44 µs per tick against 3.15 µs with the scalar
edition (7.2×), the lanes and the batched sums together.

## 10. Allpass runs (2026-10-02)

`dsp::AllpassRuns<N>` and `dsp::AllpassLanes` (keel/dsp/allpass_runs.hpp) run one cascade of second-order
allpass sections on several independent inputs at once, each section's two coefficients stored once for every
run. They were promoted from the DSP library's experiment (docs/dsplib-research.md, DL-002 and DL-003, on
work/dsp-library 69e3c760) at UnReal Reverb's request, whose dispersion runs three copies of each line's
cascade.

**The arithmetic.** A section is H(z) = (a2 + a1 z^-1 + z^-2) / (1 + a1 z^-1 + a2 z^-2), with
`allpassSection(radius, angle)` giving a1 = -2 r cos theta and a2 = r^2, UnReal Reverb's formula, which the
pinned digest below holds (any grouping of it rounds the same way, since -2 is an exact scaling).
Every run evaluates it in transposed direct form II with the reversed numerator written out:
`y = a2 x + s1`, `s1 = (a1 x - a1 y) + s2`, `s2 = x - a2 y`. That is the general TDF-II section
{a2, a1, 1, a1, a2} operation for operation, since b2 x is x itself. So a cascade built so gives the same bits
through these classes as through a general biquad cascade.

**Why it is cheaper.** A section's time is a dependency chain waiting on itself. The runs advance together,
section by section, so independent chains are in flight at once. `AllpassRuns<N>` does that in scalar code.
`AllpassLanes` holds up to four runs as the lanes of a vector, compiled per target: two SSE4.1 vectors on the
baseline, one AVX2 vector. Its kernel is chosen once, in `configure()`, so a tick costs one indirect call. An
empty cascade returns at once.

**What "the same bits" covers.** Every output that is not a NaN, in IEEE mode or with flush-to-zero and
denormals-are-zero together, which `rt::DenormalGuard` sets. With flush-to-zero alone, `x` and `1 * x` differ
for a subnormal `x`. Where two NaNs meet, the payload and sign that survive can differ between the lanes and
the scalar section (seen on clang-cl); every such output is still a NaN.

**No contraction, even in an includer's flags.** `AllpassRuns<N>::tick` is inlined into the file that calls
it, which an SDK product compiles with its own flags. Its body opens with `KEEL_NO_CONTRACT`
(keel/base/platform.hpp), clang's block-scoped `fp contract(off)`, and so do the kernels.
`dsp_allpass_runs_resist_the_including_file_s_contraction` runs the cascade in a clang-cl file compiled with
contraction on, inside a function where FMA is allowed, and the digest holds.

**The state's alignment, and copies.** The lanes' state starts at a 64-byte boundary inside its buffer, so no
32-byte access splits a cache line. The boundary is found from the buffer on every tick. A move keeps the
buffer and so the layout. A copy's buffer lies wherever the heap puts it, so the copy constructor lays the
state out again from its own boundary.

**Memory.** `footprintBytes()` gives the heap bytes each object's buffers hold, by capacity: the sections,
and the state with the lanes' cache line of slack. The allocator's own bookkeeping and `sizeof` of the object
are not counted. UnReal Reverb counts its network's memory with it rather than with a copy of the layout,
which would drift if the layout changed. The test writes the layout out, so a change has to be made there,
knowingly.

**Measured** (`allpass_runs_test.cpp`, every leg).
- **The lab's workload**: eight cascades of 75 sections, three runs each, 480,000 samples. Every output of the
  scalar edition, the baseline lanes and the AVX2 lanes carries the general cascade's bits, and the two lane
  editions carry each other's.
- **The digest.** The reference's digest is `8083ab4d0a8399c4`, the value the DSP library's lab pinned over
  the same workload.
- **Other run counts**: one to four runs through the lanes, and one, two and four scalar runs, likewise.
- **The check is not vacuous**: the two faults it exists to catch move 114,384 and 76,800 outputs.
- **The rest**: `reset()` returns a cascade to a fresh one's bits; `tick()` and `reset()` neither allocate
  nor lock; sixteen copies, an assignment and a move each keep the original's bits.

**Fault injection** (2026-10-02). Ten faults, one at a time, each built and run, and put back byte for byte.
Each was caught by the check meant for it:
- the copy kept the original's raw layout: 32,000 outputs apart, the move none;
- the scalar tick without `KEEL_NO_CONTRACT`, on clang-cl: the contraction test's digest moved;
- the AVX2 kernel factored `s1`, and the baseline kernel likewise for its high pair: 11.4 and 3.8 million
  outputs apart;
- another formula for a section's cosine: the pinned digest moved;
- the lanes taking at most three runs, and the scalar reset leaving `s2`;
- `configure()` never picking the AVX2 kernel;
- the lanes' tick allocating;
- the scalar runs coming out reversed.

A first form of the coefficient fault regrouped `-2 r cos theta`, which rounds the same way whatever the
grouping, so it was no fault; the cosine replaced it.

**Found on the way.** In the lab, a copy kept the original's raw buffer layout. A copy whose buffer fell at a
different offset from a 64-byte boundary then read its state shifted, and the first run of the copy test here
failed. A copy of a freshly configured object holds only zeros, which a shifted read leaves unchanged; whether
the lab ever copied a running one was not checked. The copy constructor fixes it, and the DSP library was told.

**NOT VERIFIED.**
- **Cost.** No Keel benchmark row exists yet. The cost figures are the DSP library's, measured in UnReal
  Reverb's own engine (DL-003), not by Keel's runner.
- **Codex's independent review** of the lab's code was pending when it was promoted. Anything it finds is fixed
  here.
