# Algorithmic reverb

`dsp::FdnReverb` (keel/dsp/include/keel/dsp/fdn_reverb.hpp, keel/dsp/src/fdn_reverb.cpp) is a stereo
feedback-delay-network reverberator that writes the wet signal only; the product mixes. It is an
original implementation derived from the published literature listed in section 7; no code, API or
structure was taken from another reverb or library. Every number in this document was measured by a
test or benchmark in the tree, or computed by the script named next to it, on 2026-09-15.

## 1. Use and contract

```cpp
#include <keel/dsp/fdn_reverb.hpp>

keel::dsp::FdnReverb reverb;
keel::dsp::FdnReverbConfig config;          // 48 kHz, 8 lines, size up to 2, pre-delay up to 0.5 s
config.sampleRate = sampleRate;
config.maxFrames = maxBlock;
if (!reverb.prepare(nrt, config)) { /* InvalidArgument, Capacity or OutOfMemory; state kept */ }

// Audio thread, once per block (or at any frame, splitting the block there):
keel::dsp::FdnReverbSettings settings;      // decay, damping, size, pre-delay, diffusion, ...
reverb.setSettings(settings);               // takes effect at the next 32-frame control tick
reverb.process(inL, inR, wetL, wetR, frames);   // in place allowed
```

- **Threads.** `prepare` on Control with processing stopped; `reset`, `setSettings`, `process` and
  the observers on one Realtime owner. `prepare` makes the only allocations (the delay rings and a
  prime table, sized from the Config). Everything else is `noexcept KEEL_RT`: no allocation, lock or
  libm call; clang-cl's Guarded build checks the annotations, and `KEEL_CHECK_REALTIME_SAFE` runs it.
- **Memory** `memoryBytes()`: the bytes `prepare` requested, the rings plus the prime table, fixed for a
  configuration and 0 before the first `prepare`; a product's cost model reads it rather than estimating
  it. Checked against the allocator's own count of what was requested, not against the same arithmetic
  written twice: 792 424 bytes for 8 lines at 48 kHz with size to 2 and pre-delay to 0.5 s, 136 248 at
  size 0.25 with no pre-delay, 2 103 400 for 16 lines at size 2 with 2 s of pre-delay.
- **Stored energy** `storedEnergy()`: the squares of what each line holds over its current length
  plus each shelf state, 0 before `prepare`. A diagnostic for tests (4.4): it reads every line, so its
  cost is the sum of the line lengths (under 16 x 2 x 90 ms of samples: at most about 138 000 reads at
  48 kHz, 1.1 million at 384 kHz), and it leaves out the diffusers, the pre-delay and the taps' reach
  beyond each line. An odd-numbered line reads through the modulation allpass whatever the depth,
  `ceil(50 us x rate) + 1` samples nearer the head (4 at 48 kHz), so for those lines the window also
  counts that many samples the allpass has already taken in, and leaves out the allpass's output state.
- **Latency** 0. **Tail** `tailSeconds()`: pre-delay, diffusers, the longest line and its output tap,
  plus 1.5 times the decay (90 dB) and the diffusers' ring-down; infinite while frozen.
- **Samples** float. Non-finite input samples are replaced by zero, finite ones clamped to +/-1e6.
- **Denormals.** The caller's `rt::DenormalGuard`, as for every recirculating Keel unit
  (docs/DSP_DESIGN.md section 1); under it the tail reaches exact zero.
- **Determinism.** Settings are applied at control ticks every 32 frames counted from `reset()` and
  ramp per sample between ticks. Output is bit-identical for every block partition provided
  `setSettings` is called at the same absolute frames, and after `reset()` with the same seed. The
  seed moves only the modulation.

| Setting | Range | Meaning |
|---|---|---|
| `decaySeconds` | 0.1 to 60 s | T60 well below `dampingHz` |
| `highDecayRatio` | 0.05 to 1 | T60 well above `dampingHz` divided by `decaySeconds` |
| `dampingHz` | 100 Hz to min(20 kHz, 0.45 fs) | transition of the decay shelf (decibel midpoint of the per-pass loss) |
| `size` | 0.25 to `maxSize` | scales every line length |
| `preDelaySeconds` | 0 to `maxPreDelaySeconds` | added before the diffusers |
| `diffusion` | 0 to 1 | input allpass gain, times 0.7 |
| `modulationDepth` | 0 to 1 | delay excursion of the modulated lines, times 50 microseconds |
| `modulationHz` | 0.05 to 5 Hz | each modulated line runs within +/-15 % of it (seeded) |
| `width` | 0 to 1 | rotates the output pair by (1 - width) x 45 degrees; 0 is mono |
| `freeze` | bool | lossless network, muted input, modulation faded out |

Every continuous setting is smoothed at the control rate (99 % in 80 ms, the D-026 convention) with
per-sample ramps; lengths (size, pre-delay) move as described in section 3.5. Values outside the
ranges are clamped and NaN lands on the lower bound. The Config takes any finite sample rate from
1 Hz up, 8 or 16 lines, `maxSize` 0.25 to 2 and `maxPreDelaySeconds` 0 to 2.

**Every rate a host can deliver** (2026-12-05, asked by Cardelli's Synthesizer, which accepts hosts from 1 kHz to
2 MHz; until then the Config refused everything outside 8 to 384 kHz). Nothing in the network depended on the window:
it is specified in seconds and every length is rounded to whole frames at the prepared rate. Three things did, and
are now explicit:

- *A floor on the lines.* A modulated line is read `allpassCenter` frames short of its length, and a fractional read
  takes Hermite taps up to two frames ahead, so a line shorter than the centre plus three frames would read a slot
  its frame has not yet written. Lines start their prime search there. At 8 kHz the shortest line is already 60
  frames, so audio rates are unchanged bit for bit; the floor acts far below them (5 frames at 1 Hz).
- *A Capacity refusal* when a line at `maxSize`, or the pre-delay, would exceed 2^30 frames (from about 6 GHz at
  `maxSize` 2), before anything is allocated. It keeps every length in 32 bits.
- *The prime search span*, 256 to 288. Below 2^30 + 100 000 no gap between consecutive primes exceeds 282 (after
  436 273 009; a segmented sieve over the whole range), and a line's search may not go below the previous line's
  prime, so a target just above a prime relies on the upward half alone. The change moves `tailSeconds()` by
  32 frames at most and no line length at audio rates.

The damping clamp needed nothing: its upper bound, 0.45 fs, wins over the 100 Hz lower bound below 222 Hz. Measured
from 1 Hz to 2 MHz with 8 and 16 lines (`dsp_fdn_reverb_is_defined_at_every_rate_a_host_can_deliver`): lengths are
distinct primes above the floor, noise and its tail stay finite and bounded, the tail falls (109 to 137 dB over
1.25 s from 4 kHz up), and two block plans give identical output. Memory and `reset()` grow linearly with the rate:
`memoryBytes()` with 16 lines, `maxSize` 2 and a 2 s pre-delay is 2.1 MB at 48 kHz, 8.4 MB at 192 kHz and 67 MB at
2 MHz, and `reset()` writes all of it. Rates between 2 MHz and the Capacity limit run the same code, unmeasured.


## 2. Structure

1. **Pre-delay.** One ring per channel, read three frames further back than the setting so that a
   cubic (Catmull-Rom) read never touches an unwritten slot.
2. **Diffusers.** Four Schroeder allpasses per channel, v[n] = x[n] + g v[n-M], y[n] = v[n-M] - g v[n]
   (Schroeder and Logan 1961). Stage j of the left channel is 0.8 ms x 1.7^j long, the right
   channel's stages are 7 % longer, all rounded to distinct primes (37, 67, 109, 191 samples left and
   41, 71, 113, 199 right at 48 kHz, as `diffuserLength()` reports them).
3. **Injection.** Each channel feeds every line with the signs of its own row of the Sylvester
   Hadamard matrix (rows 3 and 5 for 8 lines, 3 and 13 for 16), scaled by 1/sqrt(N): unit energy per
   channel, orthogonal patterns.
4. **Lines.** N rings whose lengths at size 1 spread exponentially from 30 to 90 ms (443 ms in total
   for 8 lines, 880 ms for 16: 0.443 and 0.880 modes per Hz), rounded at the prepared rate to
   distinct, ascending primes for the current size: 1439, 1693, 1973, 2309, 2699, 3163, 3691 and
   4327 samples for 8 lines at size 1 and 48 kHz (`lineLengthTarget()`). The odd lines are
   modulated (3.4).
5. **Absorption.** A first-order shelf on each line output (3.3).
6. **Feedback.** An in-place fast Walsh-Hadamard transform normalised by 1/sqrt(N) (3.1).
7. **Outputs.** Walsh rows 6 and 7 (8 lines) or 6 and 11 (16 lines), each line read 1 to 9 ms beyond
   its end at an offset of its own per channel, before the absorption (3.6): 76 to 414 samples at
   48 kHz (`outputTapOffset()`). Then the width rotation.

## 3. Design decisions

### 3.1 Feedback matrix

Delay lines coupled through a feedback matrix go back to Stautner and Puckette (1982). The network is
lossless when the matrix is orthogonal (the general condition is in Schlecht and Habets 2017); decay
then comes from the absorption alone.

- A. **Householder**, I - (2/N) 11^T: O(N) with one sum. Its diagonal is 0.750 for 8 lines and 0.875
  for 16 (off-diagonal -0.250 and -0.125), so most of each line's energy returns to the same line and
  echo density builds slowly. Rejected for 8 and 16 lines.
- B. **Normalised Hadamard** by the fast Walsh-Hadamard transform: every entry is +/-1/sqrt(N)
  (+/-0.3536 and +/-0.2500), so each pass spreads a line's energy equally over all lines, at N log2 N
  additions and N scalings. N must be a power of two, which 8 and 16 are. **Chosen.**
- C. Dense or circulant orthogonal matrices (Rocchesso and Smith 1997): more freedom, O(N^2) products
  per sample for a dense one, and no measured need here. Not taken.

The Sylvester Hadamard matrix is its own inverse, so with equal lengths a pulse would return to its
line every second pass. Distinct prime lengths remove the coincidence; the echo density measurement
(4.2) is the check.

### 3.2 Line lengths

- A. Fixed lengths prime at size 1, scaled by size: most sizes give fractional lengths and every read
  needs interpolation, whose loss (3.4) enters the loop.
- B. **Distinct primes for the current size** from a sieve built in `prepare`; a size change
  re-targets every line at the next tick (a bounded search, at most 514 table lookups per line), and
  the lengths move to their new integers (3.5). Distinct primes are pairwise coprime, so no two lines
  share a common period shorter than their product. **Chosen.**

### 3.3 Frequency-dependent decay

Jot and Chaigne (1991) make each line's attenuation proportional to its length, so that the network
loses the same number of decibels per second whatever path the energy takes and every mode decays at
the rate the setting asks for (a description is in Schlecht and Habets 2017b, section 2; Schroeder
1962 already set each comb's gain from its delay). For a line of m samples and a loss of b nepers per
sample the gain per pass is exp(-b m), with b = ln(1000) / (fs T60).

- A. A first-order low-pass per line: DC and Nyquist gains fix its shape, so there is no transition
  frequency to set.
- B. **A first-order shelf per line**, gain g0 = exp(-bLow m) at DC and g0 k^2 = exp(-bHigh m) at
  Nyquist, its decibel midpoint at the prewarped `dampingHz` w: by the bilinear transform
  b0 = g0 k (w + k) / (w k + 1), b1 = g0 k (w - k) / (w k + 1), a1 = (w k - 1) / (w k + 1). The
  per-pass loss in decibels is then a shelf in frequency, and so is the decay rate. With both losses
  zero the section is exactly the identity (b0 = 1, b1 = a1), which freeze relies on. **Chosen.**
- C. Higher-order or multi-band absorption: steeper control, several times the cost per line.
  Deferred until a product needs it.

The exponentials and the prewarp use double-precision series (no libm), so the coefficients are the
same on every toolchain and legal on the audio thread; a pass never attenuates more than 120 dB.
The design does not equalise the output: as in a room, a longer decay at some frequency also means
more energy there. A product that wants a flat initial spectrum equalises the wet signal.

Gain bound, computed 2026-09-24 by a script run outside the tree (section 5). For a first-order
section |H|^2 is a monotone function of cos w, so its largest gain over the whole frequency axis is
max(|H(1)|, |H(-1)|) of the float coefficients, and `designShelf` keeps the high loss at least the
low one, so that maximum is at DC. Over a grid of the reachable settings (six rates from 8 to
384 kHz, twelve line lengths from the shortest at size 0.25 to the longest at size 2, ten decays from
0.1 to 60 s, ratios 0.05, 0.2, 0.5 and 1, ten damping frequencies from 100 Hz to the limit) the
largest float value with the loss fully on is 0.999161: 384 kHz, the shortest line at size 0.25
(2880 samples), 60 s, ratio 1, 100 Hz.

That bound holds for settings that stand still. While settings move there is no bound, and none is
claimed. A line's shelf, taken alone, is not contractive while the 80 ms smoothing carries the decay
down: lower bounds on its time-varying l2 gain (power iteration over a finite horizon, on the float
trajectory of the smoothers and the per-sample ramps) are 1.12 (8 kHz, a 1440-sample line), 1.26
(48 kHz, 4320 samples) and 2.87 (48 kHz, 1440 samples) for 60 s to 0.1 s at ratio 0.05 and 100 Hz,
and 3.30 (48 kHz, 1440 samples) for 2 s, ratio 0.5, 4 kHz to that same setting. A length that grows
reads its line at 0.75 to 1 sample per sample and so stretches what it holds, and the moving allpass
is not energy-preserving (3.7), so neither of those is contractive either. No bound covers any of
the three. While the decay and the damping move, stability rests on a measurement of the whole
network's stored energy (4.4), taken with the modulation depth at zero and the size held. The size
glides, the moving allpass and freeze are covered only by the output-level case with random settings
every 250 ms (4.4, RMS and peak), which does not measure stored energy.

### 3.4 Modulation without interpolation loss

Slowly moving some line lengths keeps modes from ringing at fixed frequencies. The obstacle is that a
fractional read inside the loop is a filter applied once per pass (fractional-delay filters are
reviewed by Laakso et al. 1996). Per-pass magnitude at 48 kHz, computed by a short script run outside
the tree (section 5):

| Reader | 8 kHz, half-sample | 8 kHz, mean over fractions | 12 kHz, half-sample |
|---|---|---|---|
| Linear | -1.249 dB | -0.809 dB | -3.010 dB |
| Catmull-Rom (`interp::Hermite4`) | -0.226 dB | -0.119 dB | -1.072 dB |

With half the lines modulated and the 55.4 ms mean length of 8 lines, the cubic's mean -0.119 dB per
pass adds 1.07 dB/s of decay at 8 kHz (computed from the table): a tail set to 20 s there would
shorten to about 14.7 s.

- A. Linear or cubic interpolation of the modulated read: the losses above. Rejected.
- B. Windowed-sinc tables: flatter at high frequencies, but the passband ripple rises above 0 dB (a
  gain inside a lossless loop) and 8 taps are worse than the cubic below 0.1 Nyquist
  (keel/dsp/include/keel/dsp/sinc_table.hpp); each read touches 8 or 16 samples against the cubic's
  4. Rejected.
- C. A first-order allpass reader whose integer tap moves with the delay (the classic
  (1 - d) / (1 + d) fractional delay, Smith, *Physical Audio Signal Processing*, "First-Order
  Allpass Interpolation"): unit magnitude, but when the tap moves the recursion restarts with the
  wrong history. The step it injects, from d = 1.5 to 1 + 0.5: 0.011 of the signal at 3 kHz
  (-39.1 dB), 0.082 at 6 kHz (-21.7 dB), 0.526 at 12 kHz (-5.6 dB): audible crackle. Rejected.
- D. Modulating the feedback matrix instead (Schlecht and Habets 2015 modulate a unitary matrix,
  which keeps stability guaranteed): a different technique with its own cost, and it would give up
  the fast transform. Not taken.
- E. **A fixed integer read plus a first-order allpass whose coefficient follows the sine.** The
  modulated line is read at L - c whole samples, c = ceil(A) + 1 for the largest excursion A
  (2.4 samples at 48 kHz, so c = 4), and the allpass supplies d = c + A depth sin(phase) samples, d in
  [1.6, 6.4] (k in [-0.730, -0.231]). The tap never moves, so there is no restart, and the magnitude
  is 1 for every coefficient. **Chosen.**

Consequences, measured: high-band T60 with the maximum depth is 2.0193 s against 2.0107 s without
modulation and 2.0128 s by design (4.1). The pitch deviation is small by construction: 0.27 cents at
0.5 Hz and 2.72 cents at 5 Hz at full depth (computed), a mode-smearing modulation rather than a
chorus. The allpass delay falls toward one sample at high frequencies, so the excursion is largest
at low and mid frequencies, and more so at high sample rates where A spans more samples (c = 21,
k down to -0.951 at 384 kHz). Freeze fades the depth to zero (3.7).

### 3.5 Size and pre-delay changes

A change of length must not click. The lengths approach their new integer targets exponentially
(99 % in 0.3 s) through Catmull-Rom reads, never faster than 0.25 samples per sample, and land exactly
on the integer, where the read is exact again. One pass through a moving line shifts pitch by at most
+3.86 / -4.98 semitones, and content that recirculates while the lengths keep moving is shifted again
on every pass. Rejected: stepping lengths (a discontinuity per step) and crossfading two networks
(twice the cost for the whole tail).

### 3.6 Decorrelated outputs

The first version read both outputs from the line outputs at the same instant, through orthogonal
Walsh rows. The stereo test measured a tail correlation of -0.150 for 8 lines and -0.067 for 16 at
width 1 (mono impulse, 0.3 to 1.3 s); the 8-line value failed the bound of 0.1. A double-precision
model of the topology without diffusers or damping (a temporary diagnostic, removed) located the
cause: path delays commute, so a path that visits lines i then j and one that visits j then i arrive
at the two line outputs at the same instant. Any two orthogonal combinations of simultaneous line
outputs inherit that coherence:

| Taps, model with T60 2 s, 0.3 to 1.3 s | 8 lines, mono / left-only impulse | 16 lines |
|---|---|---|
| Line outputs at the same instant (rows 6 and 7 / 6 and 11) | -0.193 / -0.137 | -0.095 / -0.076 |
| Same instant, any other pair of distinct Walsh rows | RMS 0.103, worst 0.253 | RMS 0.058, worst 0.296 |
| Before the absorption, 0.5 to 2.5 ms beyond each line, one offset per channel | -0.011 / -0.020 | -0.011 / -0.016 |
| The same, 2 to 10 ms | +0.003 / +0.005 | +0.006 / -0.005 |
| The same offsets for both channels | -0.161 / -0.159 | -0.075 / -0.067 |

- A. Same-instant taps: rejected by the measurement.
- B. Picking the least correlated Walsh pair: depends on the injection rows and the window. Rejected.
- C. **Each line read beyond its end, before the absorption, at an offset of 1 to 9 ms of its own
  per channel** (a golden-ratio sequence from different starts, so a line's two offsets always
  differ by 4 ms): the coherent arrivals no longer coincide between channels, and the wide spread
  also decorrelates low frequencies, where a damped tail concentrates. The reads share the line's
  fractional position, so they are exact when settled and cost no extra filter. **Chosen.**
  Measured in the unit: +0.022 (8 lines) and +0.014 (16 lines) at width 1 (4.3).

Consequence: the outputs carry one pass less absorption than the line outputs, so the first
arrivals are heard at full level even at the shortest decays; with every setting at its minimum the
loudest second of the 60 s stability run went from RMS 0.001 to 0.290. The first arrival moved from
the shortest line to the smallest line length plus tap offset (31.8 ms at size 1, 48 kHz).

### 3.7 Freeze

Freeze ramps the losses to zero (each shelf becomes exactly the identity), the input gain to zero
and the modulation depth to zero. The last is deliberate: the first-order allpass is lossless for a
fixed coefficient but not exactly energy-preserving while its coefficient moves, and a frozen network
has no loss left to absorb the difference. A frozen tail therefore does not chorus.

While freeze fades the losses out, float rounding lifts the shelf's gain bound (3.3) slightly above 1:
at most 1 + 3.7e-5 over the same grid (384 kHz, 100 Hz, ratio 0.05, a 12211-sample line, a thousandth
of the loss left). That figure is for settled designs at sampled fractions of the loss left (0.3,
0.1, then 1e-2 down to 1e-6), not along the freeze smoother's tick-by-tick trajectory, and the
per-sample ramps between ticks were not checked. It lasts only through the fade: once the freeze smoother snaps to 1 (a residual
under 1e-6) the losses are zero and every shelf is exactly the identity.

### 3.8 What was reused

Reused: `ExpSmoother` (settings smoothing), `interp::Hermite4::evaluate` (length glides),
`fastSin`/`fastCos`/`fastFloor`/`fastLog2` (control ticks), `Rng::derive`/`Rng::unit` (modulation
phases and rates), `base::allocateAlignedArray` (pre-touched ring memory). Not reused:

- `DelayLine`: one heap vector per line and an allocation that cannot report exhaustion; the network
  needs one contiguous block, one shared head, reads before writes and three reads per line sharing
  one fractional split.
- `OnePole`/`Biquad`: they add `kAntiDenormal` to their input, and inside a frozen lossless loop that
  constant would accumulate on every pass; the shelf is also designed from the line length with the
  exact freeze identities above.

## 4. Measurements

Tests: keel/dsp/tests/fdn_reverb_test.cpp (behaviour) and fdn_reverb_quality_test.cpp (analysis),
both in `keel_dsp_tests`. The values below were printed by the MSVC Guarded run of the final build;
the clang-cl Guarded run printed the same values line for line (timings excepted).

### 4.1 Decay accuracy

Method (in the test, double precision): an impulse into both inputs; the left output through an
octave band (two second-order Butterworth high-passes at fc / sqrt 2 and two low-passes at
fc sqrt 2); the energy decay curve by backward integration (Schroeder 1965); a least-squares line
between -5 and -35 dB (the T30 range of ISO 3382-1:2009) extrapolated to 60 dB. The design column is
the shelf's prediction for the mean nominal line length.

Low band (octave at 250 Hz; bound +/-10 % of `decaySeconds`):

| Rate | Lines | Decay | Ratio | Damping | Measured T60 | Design | Error vs setting |
|---|---|---|---|---|---|---|---|
| 44.1 kHz | 8 | 0.5 s | 0.5 | 4 kHz | 0.5076 s | 0.4980 s | +1.53 % |
| 44.1 kHz | 8 | 2 s | 0.25 | 4 kHz | 1.9590 s | 1.9769 s | -2.05 % |
| 44.1 kHz | 8 | 8 s | 0.5 | 6 kHz | 7.9572 s | 7.9878 s | -0.54 % |
| 48 kHz | 8 | 0.5 s | 0.5 | 4 kHz | 0.5130 s | 0.4980 s | +2.59 % |
| 48 kHz | 8 | 2 s | 0.25 | 4 kHz | 1.9587 s | 1.9767 s | -2.07 % |
| 48 kHz | 8 | 8 s | 0.5 | 6 kHz | 7.9737 s | 7.9875 s | -0.33 % |
| 96 kHz | 8 | 0.5 s | 0.5 | 4 kHz | 0.5076 s | 0.4979 s | +1.52 % |
| 96 kHz | 8 | 2 s | 0.25 | 4 kHz | 1.9572 s | 1.9759 s | -2.14 % |
| 96 kHz | 8 | 8 s | 0.5 | 6 kHz | 7.9874 s | 7.9865 s | -0.16 % |
| 48 kHz | 16 | 2 s | 0.25 | 4 kHz | 1.9988 s | 1.9768 s | -0.06 % |
| 48 kHz | 16 | 20 s | 0.5 | 6 kHz | 19.9475 s | 19.9689 s | -0.26 % |

High band (octave at 8 kHz, `dampingHz` 1 kHz). Declared tolerance: the design's T60 varies across
the octave and, the shelf being monotonic, its band edges bound it; the measurement must lie within
0.9 times the lower and 1.1 times the higher edge value.

| Rate | Lines | Decay | Ratio | Depth | Measured T60 | Design at 5.66 / 8 / 11.3 kHz |
|---|---|---|---|---|---|---|
| 44.1 kHz | 8 | 2 s | 0.25 | 0 | 0.5107 s | 0.5110 / 0.5049 / 0.5019 s |
| 48 kHz | 8 | 2 s | 0.25 | 0 | 0.5065 s | 0.5112 / 0.5051 / 0.5020 s |
| 96 kHz | 8 | 2 s | 0.25 | 0 | 0.5037 s | 0.5120 / 0.5059 / 0.5028 s |
| 48 kHz | 8 | 4 s | 0.5 | 0 | 2.0107 s | 2.0282 / 2.0128 / 2.0051 s |
| 48 kHz | 8 | 4 s | 0.5 | 1 | 2.0193 s | same |
| 48 kHz | 16 | 4 s | 0.5 | 1 | 2.0125 s | same |
| 48 kHz | 8 | 8 s | 1 | 1 | 7.9962 s | 8.0000 s |

Every measured value is within 1.2 % of the design at the band centre.

At the damping frequency itself (2026-10-07, `dsp_fdn_reverb_decays_at_the_mean_rate_at_its_damping_frequency_at_every_rate`).
Each line's shelf has its decibel midpoint at `dampingHz`, and every line loses the same decibels per
second at DC and at Nyquist, so there the network decays at the mean of the two rates, whatever the
lengths: T60 = 2 / (1 / decay + 1 / (decay x ratio)), 0.8 s for decay 2 s and ratio 0.25. Both bands
above lie octaves from the transition, where its place hardly shows: a prewarp read at a rate fixed at
48 kHz passed them and was caught only by the stored-energy test at 8 kHz. Method: a sine at the
damping frequency into both inputs for 1 s, its last 50 ms faded out, then silence, with modulation
off; `storedEnergy()` read every 5 ms from 50 ms after the drive, and T60 from the least-squares
slope of its level over the next 30 dB. The energy the network holds is the instrument because the
lossless core (an orthogonal matrix between delays) keeps it from beating: read from one output, a
sine's decay landed 15 % either side of the design. Bound 3 %.

| Rate | Damping 2 kHz | Damping 6 kHz |
|---|---|---|
| 44.1 kHz | 0.8028 s (+0.35 %) | 0.7971 s (-0.36 %) |
| 48 kHz | 0.7905 s (-1.19 %) | 0.8022 s (+0.27 %) |
| 96 kHz | 0.8055 s (+0.68 %) | 0.7953 s (-0.59 %) |

With the prewarp at a rate fixed at 48 kHz the same test read 1.2362 and 1.2662 s at 96 kHz (+55 and +58 %:
the transition an octave up) and 0.7638 and 0.7549 s at 44.1 kHz (-4.5 and -5.6 %: 0.12 octave down).

### 4.2 Echo density

Normalized echo density after Abel and Huang (2006): in a 20 ms rectangular window, the fraction of
samples whose magnitude exceeds the window's standard deviation, divided by erfc(1/sqrt 2).
Criterion, stated before measuring: the first window centre, 10 ms or more after the first arrival,
from which the profile averaged over 30 ms reaches 0.9 and its average over the following 500 ms is
also at least 0.9. Bound: 150 ms with diffusion 1; diffusion 0 must not be denser earlier. The first
run used a 20 ms Hann window and the first output taps of 3.6 (50, 278, 50, 174 and 35 ms for the rows
below); the window was then changed to the paper's rectangular one.

| Lines | Size | Diffusion | First arrival | Dense from |
|---|---|---|---|---|
| 8 | 1 | 1 | 31.8 ms | 53 ms |
| 8 | 1 | 0 | 40.2 ms | 244 ms |
| 16 | 1 | 1 | 31.8 ms | 51 ms |
| 16 | 1 | 0 | 40.2 ms | 150 ms |
| 8 | 0.5 | 1 | 16.8 ms | 43 ms |

At 44.1 and 96 kHz (2026-10-07, the same cases with the hop the nearest whole frame to 1 ms), dense from
80.8, 236.5, 50.9, 156.7 and 36.9 ms at 44.1 kHz and 94, 279, 81, 190 and 38 ms at 96 kHz. The bound
holds at every rate. The times are not the same across rates, and should not be expected to be: the
measure counts samples, so at 96 kHz the same echoes per second are half as dense per sample, and the
prime lengths differ at each rate.

### 4.3 Stereo

Correlation coefficient of the outputs over 0.3 to 1.3 s of a mono impulse response (default
settings). Bound at width 1: |r| <= 0.1, a coherent component at least 20 dB below the rest; at
width 0.5 within 0.1 of cos(width x 90 degrees); at width 0 the outputs must be identical.

| Lines | Width 1 | Width 0.5 (expected 0.7071) | Width 0 |
|---|---|---|---|
| 8 | +0.0222 | +0.7181 | identical |
| 16 | +0.0143 | +0.7142 | identical |

### 4.4 Stability, freeze, silence, automation, tail, determinism

- **60 s at extreme settings** (repeating 2 s of full-scale noise, 2 s of full-scale impulses, 1 s of
  silence). The bound comes from the network's steady state: unit-energy injection of the inputs'
  power accumulates to (2/3) / (2 b) in the rings and a unit-norm tap reads it spread over the sum of
  the line lengths; the loudest second must stay within twice that RMS and the peak within eight
  times. All outputs finite.

  | Case | Loudest 1 s RMS | Peak | Steady-state RMS bound |
  |---|---|---|---|
  | decay 60 s, size 0.25, modulation 5 Hz full depth, 8 lines | 3.656 | 19.550 | 5.112 |
  | the same, 16 lines | 2.574 | 13.324 | 3.629 |
  | decay 60 s, size 2, pre-delay 0.5 s, 8 lines, 96 kHz | 1.314 | 6.776 | 1.808 |
  | decay 60 s, ratio 0.05, damping 100 Hz, 8 lines, 44.1 kHz | 0.624 | 2.993 | 2.556 |
  | every setting at its minimum, 8 lines | 0.290 | 1.370 | 0.816 |
  | random settings every 250 ms, freeze included, 16 lines | 0.606 | 2.721 | 3.629 |

- **Stored energy while the decay and the damping jump** (2026-09-24,
  `dsp_fdn_reverb_stored_energy_does_not_grow_while_decay_and_damping_jump`; 3.3 explains why this is
  measured rather than bounded). `storedEnergy()` sums the squares of what each line holds over its
  length and of each shelf state. 16 lines without modulation take 0.5 s of noise, then 6 s of
  silence switching between two settings every 256, 2048, 8192 or 24 000 frames, then 1 s at the
  shorter one: 60 s against 0.1 s (both ratio 0.05, 100 Hz), and 2 s, ratio 0.5, 4 kHz against that
  0.1 s setting, at sizes 0.25, 1 and 2, at 8 and 48 kHz (48 cases). The energy is read every 128
  frames from 0.1 s after the input stops. The largest rise over its lowest value so far was 0.194 dB
  (48 kHz, size 0.25, 60 s against 0.1 s every 24 000 frames; bound 1 dB). Only the 60 s against
  0.1 s cases rose at all (9 of their 24); on the other trajectory the energy only fell, so its 24
  cases are held by the tail bound alone. The measure is not an exact storage function: with the loss
  removed from the code it still moved by up to 0.059 dB. Every case ended at least 36.2 dB below
  where it started (8 kHz, size 0.25, the same trajectory; bound 20 dB). MSVC and clang-cl printed
  the same values. Fault injections: a shelf DC gain 1.01 times the design wherever a pass loses under
  0.01 neper failed the test (largest rise 16.8 dB), and so did the loss removed (no case fell). A
  factor of 1.001 was not detected (largest rise 0.225 dB): the longer lines kept the network lossy.
  The test catches growth of the network, not one line's gain slightly above 1. An observer that
  reads nothing would pass the rise and tail bounds vacuously (0 dB rise, an infinite fall), so the
  test also requires the first reading above 1e-3: `storedEnergy()` returning 0 failed all 48 cases
  there, and one that skipped the lines and summed only the shelf states failed 34 of them there and
  36 on the rise bound.

- **Freeze** (decay 3 s, full modulation depth at 2 Hz, noise continuing into the frozen network):
  1 s energy windows from 2 s to 32 s within -0.0109 / +0.0203 dB of the first (8 lines) and
  -0.0572 / +0.0249 dB (16 lines), bound +/-0.5 dB; thawed with the input silent, -55.8 dB two
  seconds later.
- **Silence** (16 lines, decay 0.3 s, ratio 0.05, 10.7 s of silence after a noise burst, under
  `rt::DenormalGuard`): the output is exactly zero from 5.98 s after the input stopped; the median
  512-frame block took 84.2 us early in the tail and 78.3 us in silence (MSVC Guarded; bound 3x).
- **Automation** (a 220 Hz tone faded in over 100 ms, 16 lines, each setting swept from its minimum
  to its maximum and back every 1.5 s through 64-frame blocks, then every setting at once). A sample
  is flagged when its sample-to-sample difference, or its second difference, exceeds 8 times that
  difference's RMS over the surrounding 20 ms (the two samples on either side left out): a sinusoid
  stays within sqrt 2 of that level, Gaussian noise exceeds 8 standard deviations about once in 10^15
  samples, and a step of height s adds s to one second difference. No sample was flagged. The largest
  ratios, left / right: decay 1.46 / 1.43, high decay ratio 1.44 / 1.42, damping 1.44 / 1.41, size
  3.91 / 3.34, pre-delay 2.47 / 2.39, diffusion 1.43 / 1.43, modulation depth 1.44 / 1.41, modulation
  rate 1.44 / 1.41, width 1.43 / 1.42, freeze 1.97 / 2.37, every setting at once 5.27 / 6.14. A step
  of 0.75 % of the local peak added to one output is flagged at its own frame. A bound relative to
  the signal's peak and the tone's frequency was tried first and rejected: content recirculating
  through moving lines is pitch-shifted again on every pass (the size sweep carried content above
  1.6 times the tone), so no fixed bandwidth can be assumed.
- **Tail**: at `tailSeconds()` the 50 ms level is -196.4 dB (decay 0.2 s, diffusion 1, 0.669 s),
  -110.3 dB (decay 2 s, pre-delay 0.1 s, 3.341 s) and -105.4 dB (decay 6 s, diffusion 0, 9.113 s)
  below the loudest 50 ms window; bound -90 dB. At 44.1 kHz -196.4, -110.0 and -105.8 dB (0.672,
  3.343 and 9.113 s), at 96 kHz -199.9, -112.9 and -108.2 dB (0.671, 3.341 and 9.110 s) (2026-10-07).
- **Lengths in seconds at 44.1, 48 and 96 kHz** (2026-10-07, the cross-rate rule): the first arrival
  between the shortest line plus the shortest and the longest output tap, at sizes 1 and 2, and within
  0.3 ms of 48 kHz's; a 0.4 s pre-delay moving it by 0.4 s to the frame; every line within 303 us and
  every diffuser within 136 us of 48 kHz's in seconds (the primes' rounding); `tailSeconds()` within
  1.3 ms of 48 kHz's (bound 5 ms: each diffuser counts about fifteen times in it); the damping clamp at
  the lower of 20 kHz and 0.45 fs. A pre-delay moved by 12.5 ms glides as 1 - 0.01^(t / 0.3 s) at
  every rate, read from impulse arrivals: each lands 1.0 to 2.0 frames early, which the Hermite read of
  a fractional delay explains (its newest tap is two frames ahead). The modulation, through
  `modulationCoefficient()`: the allpass rests at ceil(50 us x fs) + 1 samples, swings 50 us at depth 1,
  runs at the same periods (184.8, 190.7, 186.7, 218.8 ms at 5 Hz) at every rate, and its depth glides
  as 1 - 0.01^(t / 0.08 s) to within 0.0006.
- **Determinism**: bit-identical output under block plans of 4096, 1, {7, 0, 64, 1, 333}, 32,
  {31, 33} and 512 random sizes up to 700 frames, in place and with crossed input/output buffers,
  with settings changes (size, pre-delay, decay, width, damping, freeze on and off, diffusion,
  modulation) at frames 20011, 60000 and 90001; identical after `reset()`; a different seed changes
  the output only when modulation is on.
- **Primes**: every line length at sizes 0.25, 1 and 2, at 44.1, 48 and 96 kHz, for 8 and 16 lines,
  is a prime above the previous line's and within 2 % plus 8 samples of its nominal length.

### 4.5 Cost

`keel_dsp_bench` (keel/dsp/bench/fdn_reverb_bench.cpp): one stereo 512-frame block at 48 kHz with a
noise input, after 400 blocks of warm-up so that the rings hold a dense tail; modulation at full depth
and 1 Hz unless stated. Release, 2026-09-16, Intel Core i9-14900HX with the runner pinned to the 16
performance-core threads, `--min-seconds 1`, MSVC 19.44.35228 and clang-cl 22.1.8, with no build or
benchmark running beside it: the canary (`keel_rt_bench --filter spsc`) read 1.56 ns before the first
MSVC round and 1.60 ns before the last, and the total CPU load sampled just before the reverb rows read
8 % and 4 %. The first MSVC round is the one in `benchmarks/baselines/windows-x64-raptorlake-msvc-release.json`;
the Guarded file records 0 allocations per call. A round in between, during which the load reached 93 %,
measured 75.0 us for 16 lines and is discarded. Median per call:

| Benchmark | MSVC, first / last round | ns per frame | clang-cl | ns per frame |
|---|---|---|---|---|
| 8 lines | 29.9 / 29.8 us | 58.4 / 58.2 | 26.5 us | 51.8 |
| 16 lines | 53.0 / 54.7 us | 103.5 / 106.8 | 50.7 us | 99.0 |
| 8 lines, modulation off | 30.0 / 30.1 us | 58.6 / 58.8 | 27.4 us | 53.5 |

A 512-frame block at 48 kHz has a 10.7 ms budget: 8 lines use 0.25 to 0.28 % of it and 16 lines 0.48
to 0.51 %. The cost of the modulation is within the spread between rounds. The load before the clang-cl
round's reverb rows read 43 %, so its numbers are upper bounds. The 2026-09-15 measurement, with the
machine shared, read 31.7 to 32.5 us for 8 lines and 59.0 to 59.5 us for 16 lines with MSVC.

## 5. Limits

- Decays shorter than a few line round trips (below about 0.3 s at size 1) are shaped by the first
  arrivals and the diffusion more than by the absorption; accuracy is measured from 0.5 s up.
- `dampingHz` is verified through the band decay times far from it, not by measuring the transition
  frequency itself.
- At a low `dampingHz` with a small `highDecayRatio`, a short decay leaves a slow DC component: the
  first-order shelf's pole falls to `dampingHz` times k, and its group delay at DC lengthens every
  pass at the lowest frequencies. At ratio 0.05 and 100 Hz, for the shortest and longest lines at
  decays of 0.1 and 0.5 s, the pole sits between 0.19 and 2.2 Hz and the delay at DC is 0.07 to
  0.86 s per pass (computed). The network's stored energy then decays with a T60 of 3.2 s at a
  0.1 s setting (48 kHz, size 1, 16 lines), 9.7 s at size 0.25 and 6.7 s at a 0.5 s setting, where
  ratio 0.5 decays in 0.50 s. The slow part is almost pure DC: the squared mean of the left output
  from 1 to 1.5 s is 0.94 to 0.99 of its mean square. With ratio 0.05 at 0.1 s, damping at 1 kHz
  gives 0.41 s and at 4 kHz 0.15 s. Found on 2026-09-24 while writing the stored-energy test (4.4),
  measured by scratch programs outside the tree; not fixed. The decay measurements of 4.1 use damping
  of 1 kHz and above with ratios of 0.25 and above, and never reached it.
- No output equalisation, no early-reflection model, no separate early/late balance.
- Modulation is limited to 50 microseconds of excursion: it smears modes, it does not chorus.
- Size and pre-delay changes glide in pitch while the lengths move.
- The unit is float only, 8 or 16 lines. The DSP-unit conformance template covers it
  (`tests/conformance/dsp`, `conformance_dsp_fdn_reverb_conforms_with_settings_changed_mid_block`:
  realtime safety, nine block plans with settings changed between control ticks, reset, zero-frame
  calls, in place, finite output during non-finite input); a product wrapping it in a
  `processor::Model` still instantiates the processor template.
- Measurements are from Windows x64 with MSVC and clang-cl on one machine; there are no listening
  tests and no product or host integration yet.
- The review evidence (the interpolation-loss script, the correlation model, and on 2026-09-24 the
  shelf's gain bound over the settings grid and the time-varying gain of 3.3) was run outside the tree
  and is summarised here rather than committed. The stored-energy measurement of 4.4 is a test in the
  tree.

## 6. Reproduce

```
keel_dsp_tests --filter fdn_reverb          # every table above prints in the test output
keel_dsp_bench --filter fdn_reverb --json fdn.json --min-seconds 1   # Release
```

## 7. Sources

- J.-M. Jot and A. Chaigne, "Digital Delay Networks for Designing Artificial Reverberators", AES 90th
  Convention, Paris, 1991, preprint 3030. https://aes2.org/publications/elibrary-page/?id=5663
- J. Stautner and M. Puckette, "Designing Multi-Channel Reverberators", Computer Music Journal 6(1),
  52-65, 1982. https://doi.org/10.2307/3680358
- M. R. Schroeder, "Natural Sounding Artificial Reverberation", J. Audio Eng. Soc. 10(3), 219-223,
  1962. https://aes2.org/publications/elibrary-page/?id=849
- M. R. Schroeder and B. F. Logan, "'Colorless' Artificial Reverberation", IRE Trans. Audio AU-9(6),
  209-214, 1961. https://doi.org/10.1109/TAU.1961.1166351
- M. R. Schroeder, "New Method of Measuring Reverberation Time", J. Acoust. Soc. Am. 37(3), 409-412,
  1965. https://doi.org/10.1121/1.1909343
- D. Rocchesso and J. O. Smith III, "Circulant and elliptic feedback delay networks for artificial
  reverberation", IEEE Trans. Speech Audio Process. 5(1), 51-63, 1997. https://doi.org/10.1109/89.554269
- S. J. Schlecht and E. A. P. Habets, "On Lossless Feedback Delay Networks", IEEE Trans. Signal
  Process. 65(6), 1554-1564, 2017. https://doi.org/10.1109/TSP.2016.2637323
- S. J. Schlecht and E. A. P. Habets, "Accurate Reverberation Time Control in Feedback Delay
  Networks", Proc. DAFx-17, Edinburgh, 2017 (cited above as 2017b).
  https://dafx17.eca.ed.ac.uk/papers/DAFx17_paper_11.pdf
- S. J. Schlecht and E. A. P. Habets, "Time-varying feedback matrices in feedback delay networks and
  their application in artificial reverberation", J. Acoust. Soc. Am. 138(3), 1389-1398, 2015.
  https://doi.org/10.1121/1.4928394
- J. S. Abel and P. Huang, "A Simple, Robust Measure of Reverberation Echo Density", AES 121st
  Convention, San Francisco, 2006, preprint 6985. https://aes2.org/publications/elibrary-page/?id=13819
- ISO 3382-1:2009, "Acoustics - Measurement of room acoustic parameters - Part 1: Performance
  spaces". https://www.iso.org/standard/40979.html
- T. I. Laakso, V. Valimaki, M. Karjalainen and U. K. Laine, "Splitting the unit delay: tools for
  fractional delay filter design", IEEE Signal Processing Magazine 13(1), 30-60, 1996.
  https://doi.org/10.1109/79.482137
- J. O. Smith III, *Physical Audio Signal Processing*, W3K Publishing, 2010: "Hadamard Matrix",
  "Householder Feedback Matrix", "First-Order Allpass Interpolation", "Energy Decay Curve".
  https://ccrma.stanford.edu/~jos/pasp/
- V. Valimaki, J. D. Parker, L. Savioja, J. O. Smith and J. S. Abel, "Fifty Years of Artificial
  Reverberation", IEEE Trans. Audio, Speech, Lang. Process. 20(5), 1421-1448, 2012 (survey; general
  background only). https://doi.org/10.1109/TASL.2012.2189567
