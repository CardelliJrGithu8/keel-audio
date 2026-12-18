# Dynamics

The dynamics units of `keel::dsp`: a sliding peak window, the static curve of a compressor, a level
detector with attack and release ballistics, a linked feed-forward compressor built from them, and a
lookahead limiter with sample-peak and true-peak detection (section 9). They are original implementations
derived from the published sources in section 12; no code, API or naming was taken from another library.
Every number below was printed by a test or benchmark named next to it, run on 2026-09-16 on the
Windows development machine (MSVC and clang-cl, Guarded and Release).

| Unit | Header | Source | Tests |
|---|---|---|---|
| `dsp::PeakWindow<float/double>` | `keel/dsp/include/keel/dsp/peak_window.hpp` | header only | `keel/dsp/tests/peak_window_test.cpp` |
| `dsp::GainReductionCurve` | `keel/dsp/include/keel/dsp/gain_reduction_curve.hpp` | header only | `keel/dsp/tests/gain_reduction_curve_test.cpp` |
| `dsp::LevelDetector` | `keel/dsp/include/keel/dsp/level_detector.hpp` | `keel/dsp/src/level_detector.cpp` | `keel/dsp/tests/level_detector_test.cpp` |
| `dsp::LinkedCompressor` | `keel/dsp/include/keel/dsp/linked_compressor.hpp` | `keel/dsp/src/linked_compressor.cpp` | `keel/dsp/tests/linked_compressor_test.cpp` |
| `dsp::LookaheadLimiter` | `keel/dsp/include/keel/dsp/lookahead_limiter.hpp` | `keel/dsp/src/lookahead_limiter.cpp` | `keel/dsp/tests/lookahead_limiter_test.cpp` |
| shared types | `keel/dsp/include/keel/dsp/dynamics_types.hpp` (`ChannelLink`, `GainReductionReading`, `detail::CascadeGlide`) | header only | through the processors |

Benchmarks: `keel/dsp/bench/dynamics_bench.cpp`.

## 1. Use and contract

```cpp
#include <keel/dsp/linked_compressor.hpp>

keel::dsp::LinkedCompressor compressor;
keel::dsp::LinkedCompressorConfig config;
config.sampleRate = sampleRate;
config.channels = 2;
config.sidechainChannels = 2;        // 0 when the product has no external key
config.maxLookaheadSeconds = 0.01;   // bounds the delay memory
if (!compressor.prepare(nrt, config)) { /* InvalidArgument or OutOfMemory; the previous state is kept */ }

// Audio thread, once per block (or at any frame, splitting the block there):
keel::dsp::LinkedCompressorSettings settings;   // threshold, ratio, knee, attack, release, ...
compressor.setSettings(settings);               // takes effect at the next 32-frame control tick
compressor.process(inputs, outputs, frames, keyOrNull);   // in place allowed
host.reportLatency(compressor.latency());
const keel::dsp::GainReductionReading meter = compressor.reduction();   // copy out for the UI
```

- **Threads.** `prepare` on Control with processing stopped; `reset`, `setSettings`, `process` and the
  observers on one Realtime owner. `prepare` makes the only allocation (the lookahead rings). Everything
  else is `noexcept KEEL_RT` and calls no libm: coefficients come from series (sections 4.2 and 5.5).
  clang-cl's Guarded build checks the annotations with `-Wfunction-effects`, and
  `KEEL_CHECK_REALTIME_SAFE` runs every entry point under the allocation, lock and file guard.
- **Latency** `latency()` frames, the lookahead rounded to the nearest frame. **Tail** the same.
- **Samples** float audio; detector state in double (section 4.3).
- **Determinism.** Settings apply at control ticks every 32 frames counted from `reset()`; output is
  bit-identical for every block partition, including zero-frame calls, in place and with crossed
  buffers, with and without an external key (section 7.3).
- **Denormals.** The caller's `rt::DenormalGuard`, as for every recirculating Keel unit
  (docs/DSP_DESIGN.md section 1). The detector states decay geometrically toward zero in silence and
  rely on it; the key high-pass adds `kAntiDenormal` to its input like every `svfTick`.
- **Non-finite input.** A NaN or infinite sample counts as zero in the audio and in the key, so it can
  neither reach the output nor poison the recursive state (section 7.6). Keys are limited to +/-1e6
  (+120 dBFS) for detection; the audio is never clamped.

| Setting | Range | Meaning |
|---|---|---|
| `thresholdDb` | -120 to +24 dB | centre of the knee |
| `ratio` | 1 to +infinity | dB of input per dB of output above the knee |
| `kneeDb` | 0 to 48 dB | width of the quadratic knee, centred on the threshold |
| `attackSeconds` | 0 to 10 s | time constant (63 %) of a rising gain reduction; 0 follows at once |
| `releaseSeconds` | 0 to 60 s | time constant (63 %) of a falling gain reduction |
| `detection` | `Peak`, `Rms` | instantaneous power or its exponential mean |
| `rmsSeconds` | 0.1 ms to 10 s | time constant of the mean square |
| `link` | `Off`, `Max`, `Mean` | per-channel keys, the largest key power, or the mean key power |
| `makeupDb` | -24 to +48 dB | gain after the reduction |
| `lookaheadSeconds` | 0 to `maxLookaheadSeconds` (at most 0.5 s) | audio delay ahead of the detector |
| `sidechainHighPassHz` | 0 (off), 10 Hz to min(20 kHz, 0.45 rate) | Butterworth high-pass on the key only |

`setSettings` clamps every field (NaN lands on the lower bound; an unknown enumerator on the first
one). The four building blocks are public so that products can assemble other topologies (a gate, a
ducker, a meter, the limiter of section 9) without copying their maths.

## 2. Sliding peak window

`dsp::PeakWindow<Sample>` keeps the maximum (or, in `Minimum` mode, the minimum) of |x| over the last
`length()` samples. `prepare(nrt, {capacity, mode})` allocates a ring of `bit_ceil(capacity)` entries,
one sample and one 32-bit index each; `setLength` changes the window at any time within the capacity;
`tick(x)` returns the reading including x, and `process(in, out, frames)` runs it over a buffer (in
place allowed).

**Algorithm.** The monotonic wedge of Lemire (2006): a double-ended queue, kept in the ring, of the
samples that can still become the extremum, ordered by age and monotonic in value. A new sample
first lets the front leave if it has aged out of the window, then removes from the back every entry
it dominates (for a maximum, every entry not larger than itself), then joins at the back. The front
is the reading. Each sample enters and leaves the queue at most once, so n ticks cost at most
3n + capacity comparisons: one expiry test and one dominance test per tick, plus one per removal. A
single tick can still cost O(capacity) when a new extremum clears the queue, which is why the bound is
stated per run and not per sample.

**Coverage.** The reading covers `covered()` samples, which grows by one per tick up to `length()`.
After `reset()` the window is empty and reads the identity of its operation (0 for a maximum,
+infinity for a minimum), so a limiter's minimum of gain requirements starts with nothing to obey
instead of a zero gain. Shortening the window removes the entries that fall outside at once.
Lengthening cannot bring back samples the queue already dropped, so the coverage grows tick by tick
until it reaches the new length; a reference that remembered everything would need the whole history,
which is exactly the memory the wedge avoids.

**Non-finite samples** read as +infinity: a maximum reports infinity while one is inside the window
and recovers when it leaves; a minimum ignores it unless the whole window is non-finite. Either way the
queue stays ordered and bounded. A negative zero reads as +0, so a reading never carries a sign.

| Test | What it proves |
|---|---|
| `dsp_peak_window_matches_a_brute_force_reference_through_length_changes_and_resets` | 40 000 samples of noise, rising and falling ramps, ties, zeros and alternating signs, with a random length change (including 0 and beyond the capacity) every 200 ticks and a reset every 4 000, for capacities 1, 2, 3, 16, 97 and 1 000, both modes and both sample types: every reading, `value()`, `covered()` and `length()` equal the literal definition, and the queue never exceeds the coverage |
| `dsp_peak_window_non_finite_samples_read_as_infinity_and_leave_with_the_window` | the same comparison with NaN and infinite runs for capacities 1, 5 and 64 |
| `dsp_peak_window_lengthening_grows_the_coverage_and_shortening_drops_the_oldest_at_once` | the coverage rules on a hand-checked sequence; the identity readings; -0 reads +0 |
| `dsp_peak_window_block_runs_equal_single_ticks_in_place_and_for_every_partition` | eight block plans, in place, equal a tick-by-tick run |
| `dsp_peak_window_prepare_validates_and_a_failure_keeps_the_window` | capacity 0, beyond 2^24 or an unknown mode fail and keep the window, its length and contents |
| `dsp_peak_window_processing_is_realtime_safe` | reset, length changes and 64 blocks under the guard |

## 3. Gain-reduction curve

`dsp::GainReductionCurve(thresholdDb, ratio, kneeDb)` is the static curve of a downward compressor:
`reductionDb(level)` and `outputDb(level)` for a steady level in dB. It is the quadratic soft knee of
Giannoulis, Massberg and Reiss (2012, equation 4). For level x, threshold T, ratio R and knee width W,
the output level is

```
y = x                                        where 2 (x - T) <  -W
y = x + (1/R - 1) (x - T + W/2)^2 / (2 W)    where 2 |x - T| <=  W
y = T + (x - T) / R                          where 2 (x - T) >   W
```

Keel evaluates the same function as a reduction r = x - y of the overshoot d = x - T, with the half
width h = W/2 and the slope s = 1 - 1/R:

```
r(d) = 0                       for d <= -h
r(d) = s (d + h)^2 / (4 h)     for -h < d < h
r(d) = s d                     for d >= h
```

The slope form has two advantages. An infinite ratio is s = 1, an ordinary number, so a limiting curve
needs no special case; and a hard knee (h = 0) leaves the middle piece empty, so there is no division
by zero to guard (the code tests h > 0 explicitly as well, which keeps MSVC's C4723 quiet when a caller
propagates a constant hard knee). At d = -h the quadratic and its derivative s (d + h) / (2 h) are
both zero; at d = h they are s h and s, the values of the line. So the curve joins in value and slope at
both edges for every parameter set, and it stays continuous in d even when h and s are ramped sample by
sample, which the compressor does (section 5.3). `reduction(d, h, s)` is a public template so a
processor evaluates exactly the tested function.

| Measurement (`gain_reduction_curve_test.cpp`) | Result |
|---|---|
| Float curve against the published equations in double: thresholds -60 to +12 dB, ratios 1 to infinity, knees 0 to 48 dB, levels -100 to +30 dB in 0.01 dB steps (2 275 175 points) | worst 8.9e-6 dB |
| Value jump across a knee edge (double, 1e-9 dB either side) | 2.0e-9 dB |
| Slope jump across a knee edge (double, one-sided differences of 1e-5 dB) | 5.0e-5, the difference quotient's own bias; the slopes are 0 below and s above as the equations say |
| Float value jump across one ulp at an edge | 7.6e-6 dB |
| Output never falls as the input rises; reduction never negative (ratios 1 to infinity, knees 0 to 24 dB) | 0 violations in 375 015 points |

NaN parameters land on their lower bounds, a ratio below 1 counts as 1 (no expansion), and thresholds
and knees clamp to [-120, +24] dB and [0, 48] dB.

## 4. Level detector

`dsp::LevelDetector` is one channel of level detection in two stages.

- `power(x)` measures: it advances an exponential mean of x^2 with time constant `rmsSeconds` and returns
  either x^2 (`Peak`) or that mean (`Rms`). The mean runs in both modes, so switching mode finds it
  settled.
- `follow(target)` applies the ballistics to any decibel signal: y += a (target - y), with a the attack
  step while the target is above y and the release step otherwise. This is the smooth branching
  detector of Giannoulis et al. (2012, equation 17).
- `tick(x)` = `follow(powerToDb(power(x)))` is a level meter with ballistics, in dB.

A compressor does not follow the level; it follows its gain reduction (section 5), which is why the
two stages are separate.

### 4.1 Time convention

`attackSeconds`, `releaseSeconds` and `rmsSeconds` are time constants: a step is 1 - 1/e = 63.2 %
complete after that time. The per-sample step is a = 1 - exp(-1 / (seconds x rate)), so the discrete
response 1 - (1 - a)^n equals the continuous 1 - exp(-t / seconds) at every sample, at every rate.
Dynamics processors conventionally quote time constants; Keel's parameter smoothers quote 99 % times
(docs/DSP_DESIGN.md section 1, D-026). A 99 % time is 4.6 time constants; a 10-90 % rise is 2.2.

### 4.2 Coefficients without libm

`detail::oneMinusExpNegative(u)` computes 1 - e^-u as a 20-term Horner series of the fractional part
of u, times e^-floor(u) by repeated multiplication (u >= 40 returns 1, below rounding). It is exact
where it matters most: at u = 1/48 000 (a one-second time constant) the step is 2.08e-5, and computing
it as 1 - exp(-u) would cancel five of double's sixteen digits (and five of float's seven). Against `std::expm1` over u from 1e-9 to 50 its worst
relative error is 4.2e-16 (`dsp_level_detector_step_fraction_series_matches_expm1`). `setSettings` can
therefore run on the audio thread, as the compressor does at control ticks.

### 4.3 State precision

The mean square and the followed value are double. A follower with a step of 2.08e-5 stalls where
a (target - y) falls below half an ulp of y. Releasing toward a 10 dB reduction, that is 0.02 dB short
of the target in float and 4e-11 dB in double (derived from the ulp of 10, not measured). The cost is
the same on x86-64.

### 4.4 Measured accuracy

Ballistics, from a -40 dB DC level to -10 dB and back, the crossing of 63.2 % of the 30 dB step
interpolated between samples (`dsp_level_detector_attack_and_release_reach_63_percent_at_their_time_constants`):

| Rate | Attack | Measured | Error | Release | Measured | Error |
|---|---|---|---|---|---|---|
| 44.1 kHz | 0.5 ms | 0.5000 ms | +0.0011 samples | 5 ms | 5.0000 ms | +0.0006 samples |
| 44.1 kHz | 1 ms | 1.0000 ms | +0.0010 | 50 ms | 50.0000 ms | -0.0001 |
| 44.1 kHz | 10 ms | 10.0000 ms | -0.0000 | 100 ms | 100.0000 ms | -0.0003 |
| 44.1 kHz | 100 ms | 100.0000 ms | -0.0003 | 1 s | 999.9999 ms | -0.0022 |
| 48 kHz | 0.5 ms | 0.5000 ms | +0.0000 | 5 ms | 5.0000 ms | -0.0000 |
| 48 kHz | 1 ms | 1.0000 ms | +0.0000 | 50 ms | 50.0000 ms | -0.0002 |
| 48 kHz | 10 ms | 10.0000 ms | -0.0000 | 100 ms | 100.0000 ms | -0.0003 |
| 48 kHz | 100 ms | 100.0000 ms | -0.0003 | 1 s | 999.9999 ms | -0.0024 |
| 96 kHz | 0.5 ms | 0.5000 ms | +0.0000 | 5 ms | 5.0000 ms | -0.0000 |
| 96 kHz | 1 ms | 1.0000 ms | +0.0000 | 50 ms | 50.0000 ms | -0.0003 |
| 96 kHz | 10 ms | 10.0000 ms | -0.0000 | 100 ms | 100.0000 ms | -0.0006 |
| 96 kHz | 100 ms | 100.0000 ms | -0.0006 | 1 s | 999.9999 ms | -0.0048 |

The residual is the linear interpolation between two samples of an exponential, about 1/(8 n) samples
for a time constant of n samples, plus the dB conversion's 1e-5 dB against a 30 dB step. The gate is
0.02 samples. The mean square's 63 % times (1 ms, 30 ms and 300 ms at the three rates) are within
0.001 samples (`dsp_level_detector_rms_average_reaches_63_percent_at_its_time_constant_and_reads_sines`).

Readings of a 997 Hz sine of amplitude 0.5 (-6.02 dBFS), 48 kHz, over the second of two seconds:

| Detection | Mean reading | Expected | Ripple |
|---|---|---|---|
| Rms, 50 ms, instant ballistics | -9.0309 dB | -9.0309 dB, 20 log10(0.5 / sqrt 2) | 0.0139 dB p-p; a one-pole at 2f predicts 0.0139 |
| Peak, instant attack, 1 s release | -6.0279 dB | -6.0206 dB | 0.0189 dB p-p: the sampled peak misses the true one by up to 1 - cos(pi f / rate), and the release droops between peaks |

### 4.5 The fast decibel conversions

`powerToDb` uses `dsp::fastLog2` and the compressor's gain uses `dsp::dbToGain` (`fastPow2`); both are
polynomial approximations without libm (docs/DSP_DESIGN.md). Their error over the ranges the
dynamics units use (`dsp_level_detector_fast_decibel_conversions_stay_within_their_measured_error`):

| Conversion | Range | Worst error |
|---|---|---|
| `LevelDetector::powerToDb` | power 1e-18 to 1e12 (-180 to +120 dB) | 1.5e-5 dB, at -178.4 dB |
| `dbToGain` | -120 to +48 dB | 8.2e-7 relative (7.1e-6 dB) |

Both are two orders of magnitude below anything audible or measurable in a compressor's output; the
settled compressor matches the curve to 2e-6 dB (section 7.1). Power at or below 1e-18 (amplitude
1e-9) reads -180 dB, the floor of `gainToDb`.

## 5. Linked compressor

### 5.1 Structure

Per frame, for every channel c of `channels`:

```
input c --(non-finite -> 0)------------------------------------> lookahead ring c --> x gain c --> output c
key c = input c, or sidechain[c mod sidechainChannels]
key c --(non-finite -> 0, limit +/-1e6)--> [SVF high-pass] --> LevelDetector c: x^2 and its mean square
      --> Peak/Rms mix --> power p_c
all p_c --> Max and Mean --> Max/Mean mix --> shared power P
own power = p_c + link mix * (P - p_c) --> 10 log10 --> curve(threshold, half knee, slope) --> target c
target c --> LevelDetector c follow (attack while rising, release while falling) --> reduction c
gain c = 10^((makeup - reduction c) / 20)
```

Every input and key sample of a frame is read before any output sample is written, which is what lets
any output alias any input or key. With the link fully on, every channel computes the same target from
the same shared power, and channels whose followers started together (after `reset()`) carry
bit-identical reductions. The per-channel followers stay even when linked, so that switching the link
never makes a channel's gain jump to another's (section 6.4).

### 5.2 Keys

A non-null `sidechain` argument replaces the inputs as the key for that call; `config.sidechainChannels`
sets how many pointers it holds. Output channel c reads key channel c mod `sidechainChannels`: a mono key
drives every channel, and a key with as many channels as the input drives them in order. Key channels at
or beyond `channels` are not read. Swapping between the internal and an external key from one call to
the next is allowed; the ballistics smooth the change of level like any other.

### 5.3 Control grid and glides

Settings are stored by `setSettings` and read at the next control tick, every 32 frames counted from
`reset()`, as in `FdnReverb`. The quantities that move the gain or the key level glide: threshold, half
knee, slope 1 - 1/ratio, makeup, the Peak-to-Rms mix, the link mix (Off to linked), the Max-to-Mean mix
and the key high-pass frequency in octaves. Each glide is two `ExpSmoother`s in cascade, each with a
99 % time of `kSmoothingSeconds` (50 ms) at the control rate; the cascade settles 99 % in about 72 ms
and starts from zero slope. Between ticks every glided value ramps linearly per sample from where the
previous interval aimed, so rounding never accumulates and a settled value is exactly constant. Mixes
that have settled at exactly 0 or 1 select their end value directly, so a settled mode is exact rather
than an interpolation. Time constants apply at the tick: the followers keep their state, so only the
speed of what follows changes. Section 7.5 measures what this buys.

Switching `link` to `Off` leaves the Max-to-Mean mix where it was, so Mean, Off, Mean never sweeps through
Max.

### 5.4 Lookahead

The audio of every channel is written to a ring of `bit_ceil(maxLookahead + 1)` samples and read
`latency()` samples behind the write, while the detector sees the key at once: the gain starts moving
`latency()` samples before the sound that causes it reaches the output. With a 1 ms attack and 5 ms of
lookahead, the first sample of a step arrives with 99 % (1 - e^-5) of its reduction in place (section
7.4). A change of lookahead is taken at a tick: the output crossfades from the old delay to the new one
along a smoothstep 3t^2 - 2t^3 over `lookaheadFadeFrames()` (5 ms rounded up to whole control
intervals: 224 frames at 44.1 kHz, 256 at 48 kHz, 480 at 96 kHz), and a further change waits for the fade to
finish. `latency()` reports the destination at once, because a host compensates for what the unit
will settle at. The crossfade of two delayed copies is a brief comb filter; products that expose
lookahead usually fix it per session, and hosts rarely accept a latency change during playback.

### 5.5 Key high-pass

The key filter is a second-order Butterworth high-pass run as a topology-preserving state-variable
filter (`dsp::SvfCoefficients`, `SvfState`, `svfTick`, k = sqrt 2). Its response is the RBJ cookbook
high-pass with Q = 1/sqrt 2 exactly: both are the bilinear transform with prewarping of
s^2 / (s^2 + sqrt(2) s + 1) (section 6.6 explains the choice). The coefficient g = tan(pi f / rate)
comes from the Taylor series of sine and cosine (16 terms each; pi f / rate <= 0.45 pi < 1.42, so the
truncation is below 1e-30), not from libm, because it is recomputed at control ticks while the
frequency glides. Switching the filter on starts it from a clear state at `kSidechainRestHz` (1 Hz),
where it passes everything above 20 Hz within 3e-5 dB, and glides it up; switching it off glides it
back there and stops it at the tick that finds it settled. Neither direction steps the key.

### 5.6 Readings

`reduction()` returns the largest current and block-maximum reduction across channels, and
`reduction(channel)` one channel's: the reduction applied at the last frame processed, and the largest
over the frames of the most recent `process` call with frames > 0 (a zero-frame call leaves both
unchanged). Both exclude makeup. They are plain members for the realtime owner to copy into whatever
it publishes; nothing in the unit is shared across threads.

### 5.7 Tests

| Test | What it proves |
|---|---|
| `dsp_linked_compressor_static_curve_matches_the_formula_once_settled` | DC levels -60 to +12 dB, Peak and Rms, makeup 0 and 6 dB, hard and 10 dB knees: the settled gain equals the curve |
| `dsp_linked_compressor_gain_reduction_reaches_63_percent_at_the_attack_and_release_times` | a 15 dB reduction rises and falls through 63.2 % at the attack and release time constants at 44.1, 48 and 96 kHz |
| `dsp_linked_compressor_output_is_bit_identical_for_every_block_partition` | three channels with settings changes (detection, link, knee, makeup, key high-pass, lookahead changes that overlap a fade): eight block plans with and without a two-channel key, plus in-place and crossed buffers, equal one reference |
| `dsp_linked_compressor_silence_stays_zero_and_signals_below_the_knee_pass_bit_exactly` | silence gives exact zeros and zero readings; a -24 dBFS sine under a knee starting at -23 dB leaves delayed by 192 frames and otherwise bit for bit |
| `dsp_linked_compressor_lookahead_lands_an_impulse_at_the_reported_latency` | lookahead 0 to 20 ms at three rates: `latency()` is the rounded frame count and each channel's impulse lands exactly there with its exact value; a step's first output sample carries the predicted reduction with and without lookahead |
| `dsp_linked_compressor_external_key_drives_the_gain_and_its_high_pass_touches_only_the_detector` | a silent key leaves loud audio untouched bit for bit; a loud mono key reduces both channels of quiet audio by the curve at its RMS; a 2 kHz key high-pass hides a loud 50 Hz tone from the detector while the tone leaves at full level; the high-pass corner reads 3.0103 dB low |
| `dsp_linked_compressor_links_balance_channels_by_the_loudest_or_the_mean_key` | identical channels give identical outputs in all three modes; with -10 and -40 dB channels, Off reduces only the loud one (the quiet one passes bit for bit), Max reduces both by the loud one's amount and Mean by the curve at the mean power |
| `dsp_linked_compressor_readings_report_the_current_and_block_maximum_reduction` | block maximum and current reduction against the exact exponential release; zero-frame calls keep the readings |
| `dsp_linked_compressor_automation_of_every_setting_is_click_free` | thirteen jumps of every setting on two tones, the relative click detector of section 7.5 |
| `dsp_linked_compressor_reset_restores_the_output_of_a_fresh_instance` | a used instance, reset, renders what a fresh one renders |
| `dsp_linked_compressor_prepare_validates_and_a_failure_keeps_the_state` | nine invalid configurations fail before and during use and leave the output identical to an untouched twin; a new preparation re-clamps the lookahead |
| `dsp_linked_compressor_non_finite_samples_count_as_silence_in_the_audio_and_the_key` | NaN and infinities in the audio and the key give the same output, bit for bit, as zeros there; -3e38 input stays finite |
| `dsp_linked_compressor_settings_clamp_to_their_ranges` | NaN and out-of-range settings land on their bounds (the key high-pass bound follows 0.45 of the rate) and still process to finite output |
| `dsp_linked_compressor_processing_is_realtime_safe` | reset, settings, 64 blocks with and without the key, and readings under the guard |
| `dsp_linked_compressor_key_high_pass_form_keeps_low_cutoffs_where_the_rbj_biquad_loses_its_poles` | the measurement behind section 6.6 |

## 6. Design decisions

### 6.1 Where the ballistics act

- **A. Smooth the level before the curve.** The reduction starts only once the smoothed level crosses
  the threshold, so the attack depends on where the signal came from. A DC step from -80 dB to 0 dB
  against a -20 dB threshold with a 10 ms time constant crosses the threshold after tau ln 4 = 13.9 ms and
  reaches 63 % of its final reduction after 2.39 tau (derived). A signal already near the threshold
  reaches it after about one tau. The release has the mirror problem.
- **B. Smooth the gain reduction in dB after the curve.** Giannoulis, Massberg and Reiss (2012) compare the
  placements and recommend this one: below the knee the target is exactly zero, so level movements there
  cost nothing and cannot delay the next attack, and a step to any level above the knee reaches 63 % of
  its reduction in one time constant. **Chosen**; measured in section 7.2.
- **C. Smooth the linear gain after the curve.** A time constant in linear gain means different things
  at different depths: 63 % of a change from 0 dB to -20 dB in linear gain is -7.3 dB, only 37 % of the
  change in dB.

### 6.2 Branching form

- **A. Smooth branching** (Giannoulis et al., equation 17): one state, attack coefficient while the target
  is above it, release otherwise. Attack and release are independent time constants. **Chosen.**
- **B. Decoupled** (their equations 18-19): a release stage feeding an attack stage. The attack then
  smooths the release as well, so the release time depends on the attack; the character suits peak
  meters more than a compressor with separately quoted times.
- **C. Return-to-zero forms** (their equations 13-16) decay toward zero between peaks, which makes the
  ripple depend on the level.

### 6.3 RMS

- **A. Exponential mean square**, an analog RMS detector's behaviour: one multiply-add per sample, no
  memory, nothing to drift. A sine's ripple is that of a one-pole at twice its frequency, and the test
  measures the prediction (0.0139 dB peak to peak at 997 Hz with 50 ms). **Chosen.**
- **B. A rectangular window** of N samples with a running sum reads a periodic signal exactly when N is a
  multiple of its period, but needs a ring per channel sized by the longest window and a periodic exact
  re-summation to stop float drift. The limiter slice can still use a box average for a different job
  (turning a minimum gain into a smooth one).

### 6.4 Linking

Where to combine:

- **A. The key powers, before the curve.** **Chosen.** For Max it gives the same target as the largest
  per-channel reduction (the curve never falls), at the cost of one level conversion and one curve per
  frame instead of one per channel.
- **B. The per-channel reductions, after the curve or after the followers.** For Mean, averaging reductions
  halves a one-sided reduction whatever the level: one channel 20 dB over a 4:1 threshold and the other
  silent get 7.5 dB, where the mean power gets 12.7 dB (the test measures 12.74553 dB for its levels).

In which domain Mean averages: powers (the RMS of all channels together; equal to each channel's level
when the channels are identical, finite when one is silent) were chosen over decibels, whose mean
collapses toward -180 dB when one channel is silent, and over amplitudes, which have no energy meaning
for Rms detection.

Followers: one shared follower when linked would be cheaper, but switching `link` would make every other
channel's gain jump to the shared one. Each channel keeps its follower and follows the shared target, so
identical channels stay bit-identical and a link change glides (section 5.3).

### 6.5 Parameter smoothing

- **A. Apply settings at the tick and hold them for 32 frames.** A 36 dB makeup change through a 50 ms
  smoother would still step 2.2 dB at the first tick.
- **B. One `ExpSmoother` per setting with per-sample ramps between ticks**, the scheme `FdnReverb` uses.
  The first run of the automation test with this scheme flagged five samples at two events: a makeup jump
  from +12 to -24 dB, where the exponential starts at its full slope (0.067 dB per sample) and the gain's
  slope changes abruptly at the tick; and switching the key high-pass off together with Rms to Peak
  detection, which stepped the key level and started the 5 ms attack at full slope. The worst difference
  was 17.3 times its local level, against a threshold of 8.
- **C. Two cascaded smoothers per setting, with per-sample ramps**, applied also to the detection mode,
  the link mode and the high-pass switch. A glide starts from zero slope and nothing steps the key.
  **Chosen**; the worst ratio with every setting automated is 2.2, against 1.4 with none (section 7.5).
  It costs 16 smoother ticks per control interval instead of 5, which the benchmark cannot see.

### 6.6 Key high-pass form

The brief suggested reusing the RBJ biquad. `BiquadCoefficients::highpass` with `Biquad` has exactly the
wanted response, but a key high-pass is often set low and runs at whatever rate the host uses, and at low cutoff-to-rate ratios the float denominator no longer holds its
poles: 1 + a1 + a2, the distance that keeps them inside the unit circle, falls below the rounding of a1
and a2. (A sub-bass product's key high-pass typically sits at 20 to 60 Hz.) `docs/DSP_DESIGN.md` and `filters.hpp` already say to use the state-variable filter for very low
or modulated cutoffs, and this cutoff glides. The measurement feeds both forms a unit step for two
seconds; the exact high-pass has decayed to nothing after the first
(`dsp_linked_compressor_key_high_pass_form_keeps_low_cutoffs_where_the_rbj_biquad_loses_its_poles`):

| Cutoff, rate | 1 + a1 + a2 exact | float RBJ | RBJ biquad, largest output in the second second | TPT SVF |
|---|---|---|---|---|
| 10 Hz, 768 kHz | 6.69e-9 | 5.96e-8 (+791 %) | 4.9e-3 | 3.6e-7 |
| 10 Hz, 384 kHz | 2.68e-8 | 0 (on the unit circle) | 0.144 | 0 |
| 20 Hz, 192 kHz | 4.28e-7 | 4.77e-7 (+11 %) | 2.9e-3 | 0 |
| 10 Hz, 96 kHz | 4.28e-7 | 4.77e-7 (+11 %) | 2.9e-3 | 0 |
| 30 Hz, 48 kHz | 1.54e-5 | 1.54e-5 | 8.0e-5 | 0 |

The TPT state-variable filter (Simper 2013; `dsp::SvfCoefficients`, `svfTick`) is the same bilinear
design, so its response is identical, while its coefficients g = tan(pi f / rate) and
a1 = 1 / (1 + g (g + k)) neither cancel nor move a pole outside the circle, and its integrator states
accept a coefficient change at every tick. **Chosen.** The corner measurement (3.0103 dB, section 7.7)
confirms the response.

### 6.7 Coefficients without libm

- **A. `std::exp` and `std::tan` at control ticks.** Bounded in practice, but `FdnReverb` and this brief
  keep libm off the audio thread, and nothing needs it.
- **B. The float approximations of `math.hpp`** (`fastExp`): their 6e-7 relative error on e^-u is a 3 %
  error on a one-second time constant's step of 2.08e-5 at 48 kHz.
- **C. Double series** for 1 - e^-u (section 4.2) and for sin and cos (section 5.5). **Chosen.**

### 6.8 Lookahead changes

- **A. Fixed at prepare.** Simplest, but a product could not offer the control at all.
- **B. Move the read position at once.** A discontinuity in the audio.
- **C. Crossfade the old and new read positions** along a smoothstep over whole control intervals, one
  fade at a time. **Chosen.** The automation test changes the lookahead twice without a flag.

### 6.9 Peak window algorithm

- **A. Rescan the window** per sample: O(L), 480 comparisons per sample for 10 ms at 48 kHz.
- **B. A heap with lazy deletion:** O(log L), and the heap order is not the age order, so expiry needs an
  index map.
- **C. Van Herk / Gil-Werman blocks:** O(1) worst case per sample, but streaming needs 2L of memory and a
  fixed block layout, so a length change rebuilds the blocks.
- **D. Lemire's monotonic wedge:** O(1) amortised, at most L queued entries, and a length change is legal
  at any tick. **Chosen.**

### 6.10 Non-finite samples

- **A. Pass them through.** The audio path has no recursion, but the key high-pass and the followers do:
  one NaN would poison them for good.
- **B. Clamp the audio.** It would alter valid material.
- **C. Replace non-finite samples by zero in the audio and the key, and limit finite keys to +/-1e6 for
  detection only.** **Chosen**; the test shows NaN and infinities give the same output as zeros, bit for
  bit.

## 7. Compressor measurements

### 7.1 Static curve

DC input from -60 to +12 dB in 1 dB steps, threshold -20 dB, ratio 4, hard and 10 dB knees, makeup 0
and 6 dB, Peak and Rms detection, half a second to settle: the worst difference between the measured
gain and makeup minus the curve in double is **2.0e-6 dB** over 584 levels
(`dsp_linked_compressor_static_curve_matches_the_formula_once_settled`).

### 7.2 Attack and release of the gain reduction

A DC step from -40 dB to -10 dB against a -30 dB threshold at 4:1 (15 dB of reduction) and back, the
reduction read after every frame (`dsp_linked_compressor_gain_reduction_reaches_63_percent_at_the_attack_and_release_times`):

| Rate | Attack | Measured | Error | Release | Measured | Error |
|---|---|---|---|---|---|---|
| 44.1 kHz | 1 ms | 1.0000 ms | +0.0010 samples | 50 ms | 50.0000 ms | +0.0000 samples |
| 44.1 kHz | 10 ms | 10.0000 ms | -0.0000 | 500 ms | 500.0000 ms | +0.0008 |
| 48 kHz | 1 ms | 1.0000 ms | +0.0000 | 50 ms | 50.0000 ms | +0.0000 |
| 48 kHz | 10 ms | 10.0000 ms | -0.0000 | 500 ms | 500.0000 ms | +0.0009 |
| 96 kHz | 1 ms | 1.0000 ms | +0.0000 | 50 ms | 50.0000 ms | +0.0001 |
| 96 kHz | 10 ms | 10.0000 ms | -0.0000 | 500 ms | 500.0000 ms | +0.0017 |

The times do not depend on the level the step starts from (section 6.1): the target below the knee is
exactly zero.

### 7.3 Determinism

Three channels of noise under moving envelopes, two seconds at 44.1 kHz, with four settings changes that
switch detection, link, knee, makeup, the key high-pass, ratio to infinity and the lookahead (one change
arriving during another's fade). Eight block plans (single frames; 7, 0, 64, 1, 333; the grid; 31 and
33; 0 and 5; 1 000; 127, 2, 0, 900; 512 random sizes up to 700) each equal the 4 096-frame reference, with
and without a two-channel external key, and in-place and crossed buffers equal it too: 18 of 18
identical (`dsp_linked_compressor_output_is_bit_identical_for_every_block_partition`).

### 7.4 Lookahead

Lookahead 0, 0.5, 1, 5 and 20 ms at 44.1, 48 and 96 kHz: `latency()` equals the rounded frame count and
each channel's impulse lands exactly there, at its exact value, with zeros elsewhere. A 0.9 amplitude
step against -20 dB at 10:1 with a 1 ms attack (17.18 dB of full reduction) at 48 kHz:

| Lookahead | Reduction of the step's first output sample | Predicted 17.18 (1 - e^-(latency + 1)/48) |
|---|---|---|
| none | 0.354 dB | 0.354 dB |
| 5 ms (240 frames) | 17.063 dB | 17.063 dB |

### 7.5 Automation

Two tones (220 Hz at -6 dBFS, 330 Hz at -12 dBFS) through thirteen settings jumps 100 ms apart: threshold
-30 to 0 to -50 dB, ratio 4 to infinity to 1.5 to 8, knee 6 to 24 dB, makeup 0 to +12 to -24 to 0 dB,
Peak to Rms and back, link Max to Off to Mean, the key high-pass on at 500 Hz, to 5 kHz and off, the
lookahead to 3 ms and back, attack 5 to 0.5 ms and release 100 to 20 ms. The relative click detector
compares each first and second difference with its RMS over the surrounding 20 ms (the five samples
around it excluded) and flags ratios above 8
(`dsp_linked_compressor_automation_of_every_setting_is_click_free`):

| Channel | Worst ratio, no automation | Worst ratio, automated | Flags |
|---|---|---|---|
| left | 1.42 | 2.21 | 0 |
| right | 1.46 | 1.78 | 0 |

Section 6.5 records the 17.3 that single-stage smoothing and a stepping key produced.

### 7.6 Silence, bypass by level, non-finite input

- Silence in gives exact zeros out and zero readings, with the key high-pass running.
- A -24 dBFS sine under a knee that starts at -23 dB leaves delayed by the lookahead and otherwise bit for
  bit, in Peak and Rms detection (`dsp_linked_compressor_silence_stays_zero_and_signals_below_the_knee_pass_bit_exactly`).
- NaN and infinities placed every 997 frames in the audio and the key produce the same output, bit for
  bit, as zeros in their place; a -3e38 DC input stays finite and negative
  (`dsp_linked_compressor_non_finite_samples_count_as_silence_in_the_audio_and_the_key`).

### 7.7 Keys and links

| Measurement | Result |
|---|---|
| External mono key, 1 kHz sine at 0.5 (-9.03 dB RMS), quiet input, Rms 50 ms, -30 dB at 4:1: mean reduction over the second second | 15.7312 dB, curve 15.7268 dB (+0.0044 dB, consistent with a 1 ms attack riding the peaks of the mean square's 0.014 dB ripple); both channels identical; applied to the audio 15.7312 dB |
| 50 Hz tone at 0.5, internal key, no key high-pass | 15.82 dB of reduction, output 15.82 dB down |
| The same with a 2 kHz key high-pass | 0.00000 dB of reduction, output level change +0.00000 dB |
| Key tone at the high-pass corner (1 kHz) against the same tone 3.0103 dB lower unfiltered | 13.4739 dB both |
| Link Off, -10 dB and -40 dB DC channels | 15.00000 dB and 0 (the quiet channel passes bit for bit) |
| Link Max | 15.00000 dB on both |
| Link Mean | 12.74553 dB on both, the curve at the mean power exactly |

## 8. Cost

`keel_dsp_bench`, Release, stereo, 512 frames at 48 kHz, a level swinging 30 dB around the threshold twice
a second, `--min-seconds 1`. The runner is pinned to the 16 performance-core threads. Measured 2026-09-16
with no build or benchmark running beside it:
- the canary (`keel_rt_bench --filter spsc`) read 1.63 ns before the first MSVC round and 1.70 ns before the second;
- the total CPU load sampled before each row group read 6 to 10 %.

The first MSVC round is the one in `benchmarks/baselines/windows-x64-raptorlake-msvc-release.json`, and the
Guarded file records 0 allocations per call.

| Row | MSVC, rounds 1 / 2 | clang-cl | Budget (MSVC / clang-cl) |
|---|---|---|---|
| `dsp_linked_compressor_48k_stereo_512_peak` | 13.0 / 13.15 µs (25 ns/frame) | 13.85 µs | 0.12 % / 0.13 % |
| `dsp_linked_compressor_48k_stereo_512_rms` | 13.4 / 13.55 µs | 15.2 µs | 0.13 % / 0.14 % |
| `dsp_linked_compressor_48k_stereo_512_rms_unlinked_key_highpass_lookahead` | 18.0 / 17.9 µs | 19.45 µs | 0.17 % / 0.18 % |

For scale, the loudness meter's stereo row is 2.9 µs in the same baseline. The compressor's per-sample work, per
channel, is:
- a key filter (optional);
- one multiply-add of the mean square;
- a `fastLog2` with its division;
- a curve and a double one-pole;
- a `fastPow2` and a multiply.

No SIMD path exists yet (section 10). An earlier session, with other work running, read 17 to 26 µs for these
rows.

## 9. Lookahead limiter

`dsp::LookaheadLimiter` (keel/dsp/include/keel/dsp/lookahead_limiter.hpp, keel/dsp/src/lookahead_limiter.cpp,
tests keel/dsp/tests/lookahead_limiter_test.cpp) holds 1 to 64 channels under a ceiling.

### 9.1 Use and contract

```cpp
#include <keel/dsp/lookahead_limiter.hpp>

keel::dsp::LookaheadLimiter limiter;
keel::dsp::LookaheadLimiterConfig config;
config.sampleRate = sampleRate;
config.channels = 2;
config.lookaheadSeconds = 0.005;                        // fixed for this preparation
config.detection = keel::dsp::LimiterDetection::TruePeak; // or SamplePeak
if (!limiter.prepare(nrt, config)) { /* InvalidArgument or OutOfMemory; the previous state is kept */ }
host.reportLatency(limiter.latency());

// Audio thread:
keel::dsp::LookaheadLimiterSettings settings;   // ceilingDb, releaseSeconds, link
limiter.setSettings(settings);                  // takes effect at the next 32-frame control tick
limiter.process(inputs, outputs, frames);       // in place allowed
```

| Setting or Config | Range | Meaning |
|---|---|---|
| `lookaheadSeconds` (Config) | 1 to 100 ms | the attack ramp and the hold, L = round(seconds x rate) frames |
| `detection` (Config) | `SamplePeak`, `TruePeak` | what the ceiling applies to (sections 9.3 and 9.4) |
| `ceilingDb` | -60 to +12 dBFS | converted exactly: within 1.2e-15 of 10^(dB/20) |
| `releaseSeconds` | 0 to 10 s | time constant of the recovery, in dB (section 9.6) |
| `link` | `Off`, `Max` | own gain per channel, or every channel at the smallest channel gain; `Mean` counts as `Max` |

- **Threads, memory, realtime.** As the compressor: `prepare` allocates, per channel, an audio ring of
  `bit_ceil(latency + 1)` samples, two gain rings of `bit_ceil(L + 2)` samples and a `PeakWindow` of L + 1
  entries, plus one `TruePeakDetector` in TruePeak mode; everything else is `noexcept KEEL_RT`, allocates
  nothing and calls no libm (the ceiling uses `detail::exponential`, the release step `detail::ballisticStep`).
- **Latency** `latency()` = L + `detectorLatency()`: 24 frames in TruePeak mode below 176.4 kHz, 0 otherwise.
  **Tail** the same.
- **Determinism.** Settings apply at control ticks every 32 frames from `reset()`; the ceiling (in dB) and the
  link glide through two cascaded smoothers of 50 ms each and ramp per sample; the release time applies at the
  tick. Output is bit-identical for every block partition (section 9.6).
- **Non-finite input** counts as zero; a detector reading that overflows counts as infinite, which asks for
  a gain of zero. **Denormals:** the caller's `rt::DenormalGuard`; the release snaps to 0 dB below 5.7e-6 dB,
  so a limiter at rest applies exactly unity.
- **Lookahead and detection are fixed** for a preparation, because both set the latency (section 9.5.4).

### 9.2 Gain path

Per channel c and frame n (in TruePeak mode, n indexes the detector's readings, which trail the input by 24
frames):

```
peak      p = |x|, or the TruePeakDetector reading of the sample and the three points after it
required  r[n] = 1 if p <= a, a / p if p is finite, 0 otherwise;   a = ceiling (1 - 2^-22), in float
TruePeak  r[n] = min(r[n], own r[n - 1])      (the reading also binds the next sample's gain, 9.4)
hold      m[n] = min of r over [n - L, n]     (PeakWindow, Minimum, capacity L + 1)
release   A = attenuation in log2 units; A <- A keep, keep = exp(-1 / (release x rate))
          if -log2 m >= A: A = -log2 m, h = m       else: h = min(m, 2^-A)   (A < 2^-20 snaps to 0)
average   s[n] = mean of h over [n - L, n]    (running double sum, re-added from its ring every L + 1 frames)
cap       g_own[n] = min(s[n], r[n - L])      (the requirement of the very sample this gain multiplies)
link      g = g_own + mix (min over channels of g_own - g_own),  mix gliding to 0 (Off) or 1 (Max)
output    y = g x[n - latency]
```

The hold keeps each requirement for L + 1 frames and the mean of L + 1 held values turns that into a ramp
of L + 1 frames that arrives exactly at the sample: every term of s[n] is at most r[n - L], because each
hold window [k - L, k] for k in [n - L, n] contains n - L. Before the first frame the limiter has seen
silence: the rings hold unity and the empty `PeakWindow` reads +infinity, the identity of its minimum.

### 9.3 The sample-peak guarantee

**Claim.** In both modes every output sample satisfies |y| <= `ceilingGain()` of the frame that read its
peak (the frame it entered in SamplePeak mode, 24 frames later in TruePeak mode), in float arithmetic, with
no tolerance.

**Why it holds.** g <= g_own <= r[n - L] = fl(a / p) with p >= |x| for that very sample (the detector's
point 0 is the sample itself). The interpolation toward the smallest channel gain never exceeds the own
gain (the added term is not positive, and rounding to nearest cannot cross a representable bound). With one
float rounding up by at most half an ulp (relative 2^-24) in the conversion of a, one in the division and one
in the final product, |y| <= ceiling (1 - 2^-22)(1 + 2^-24)^3 < ceiling. The cap at r[n - L] makes the claim
independent of the running sum's rounding. The margin costs 2.1e-6 dB.

**Measured** (`dsp_lookahead_limiter_no_output_sample_exceeds_the_ceiling`): 336 renders of 0.45 s, two
channels each: 44.1, 48 and 96 kHz; SamplePeak and TruePeak; 1 and 5 ms; link Off (release 20 ms) and Max
(release 0); ceilings -0.1 and -6 dB; seven families reaching 3 to 60 dB over the ceiling:

| Family | Content |
|---|---|
| sines near Nyquist | 0.499, 0.49, 0.45 and 0.4 fs in turn, 0.1 s each, rising level, phase jumps between them |
| square waves | +/-3 at fs / 8 and at 97 Hz |
| bursts | 40 ms tone bursts at +20 dB over -40 dB noise |
| clipped noise | white noise x 8 clipped at +/-5 |
| steps | DC segments of 1 to 400 frames between -20 and +30 dB with random signs |
| impulses | single samples up to 1000 in -10 dB noise |
| Nyquist jumps | a carrier at 0.4995 fs whose level jumps 26 dB every 50 to 500 frames |

No sample exceeded its ceiling. The largest |y| / ceiling was 0.999999832 (1 - 1.7e-7). In SamplePeak mode
every family reached at least 0.9 of the ceiling (the test checks it; the lowest was 0.999999771); in
TruePeak mode clipped noise kept its samples at 0.58 to 0.75 of the ceiling and square waves at 0.88 with
5 ms, because their oversampled points reach the ceiling first.

### 9.4 True peak

A sample-peak limiter is not a true-peak limiter. The same families through SamplePeak mode at 5 ms, read
by an independent `TruePeakDetector` on the output, overshoot the ceiling by up to 7.4 dB:

| Rate | Near Nyquist | Square | Bursts | Clipped noise | Steps | Impulses | Nyquist jumps |
|---|---|---|---|---|---|---|---|
| 44.1 kHz | +4.562 | +3.488 | +0.693 | +6.774 | +1.819 | +0.321 | +3.272 |
| 48 kHz | +3.268 | +3.488 | +0.784 | +7.138 | +2.064 | +0.671 | +3.272 |
| 96 kHz | +5.279 | +3.488 | +0.458 | +7.397 | +2.060 | -0.000 | +2.547 |

TruePeak mode reads the input with the ITU-R BS.1770 Annex 2 detector (docs/LOUDNESS_METERING.md section 3)
and delays the audio by its 24 frames. The output's oversampled points can still exceed the ceiling, because
the gain changes across the interpolator's 48 taps. The declared bound comes from a first-order analysis.

**Derivation.** An oversampled output point at t = k + tau (tau = q / F) is y(t) = sum_i w_i y[k + i], with
the interpolator row w for that point (unit DC gain). Write each gain as g[k + i] = G(t) + e_i, where G(t) is
the gain interpolated linearly between g[k] and g[k + 1]:

y(t) = G(t) x(t) + sum_i w_i e_i x[k + i]

1. **The first term never exceeds the ceiling.** The reading of the interval [k, k + 1) is at least |x(t)|
   and binds g[k] and, through the extension r[n] = min(r[n], r[n - 1]), g[k + 1]; so G(t) |x(t)| <= ceiling.
   Without the extension G(t) can rise above g[k] on the release side of a peak.
2. **The second term is the gain's curvature and its motion across the kernel.** Where the output has no
   headroom the neighbouring samples are at most about ceiling / G in magnitude, and a gain moving at a
   relative rate sigma per sample has |e_i| <= sigma G |i - tau|. Then |sum_i w_i e_i x[k + i]| <=
   sigma C ceiling, with C = max over the row points of sum_i |w_i| |i - tau|. Computed from the rows
   (`interpolatorConstant` in the test): **C = 7.0994** at 4x and at 2x.
3. **The relative rate is at most 1 / (L + 1).** The gain is a mean of L + 1 values in [0, 1], and the point
   with no headroom is the start of an attack ramp, where the gain falls from its held value by at most
   that value over L + 1 frames. At the end of a ramp the reading binds the gains at both ends of the
   interval, and the earlier samples, which entered at the lower level the ramp came from, carry headroom
   the ramp has already made.

**Declared bound:** overshoot <= 20 log10(1 + 7.0994 / (L + 1)) dB, as read by an Annex 2 detector with the
same interpolator. The analysis is first-order: it assumes the gain is locally linear and the level
locally constant over the kernel, so it is a design figure checked by measurement, not a proof for every
signal. It gives 1.27 dB at 1 ms and 44.1 kHz (L = 44), 0.27 dB at 5 ms and 0.07 dB at 20 ms; at 96 kHz,
where the detector interpolates 2x, 0.61, 0.13 and 0.03 dB.

**Measured** (`dsp_lookahead_limiter_true_peak_overshoot_stays_within_the_derived_bound`): the seven families,
releases 0 and 50 ms, ceiling -1 dB, the worst of the two releases per family, in dB over the ceiling:

| Rate | Lookahead | Near Nyquist | Square | Bursts | Clipped noise | Steps | Impulses | Nyquist jumps | Worst | Bound |
|---|---|---|---|---|---|---|---|---|---|---|
| 44.1 kHz | 1 ms | +0.285 | +0.004 | +0.040 | +0.129 | +0.103 | +0.004 | +0.116 | **+0.285** | 1.272 |
| 44.1 kHz | 5 ms | +0.059 | +0.001 | +0.023 | +0.009 | +0.001 | +0.000 | +0.023 | **+0.059** | 0.273 |
| 44.1 kHz | 20 ms | +0.014 | +0.000 | +0.000 | +0.002 | +0.000 | -0.000 | +0.006 | **+0.014** | 0.070 |
| 48 kHz | 1 ms | +0.107 | +0.005 | +0.081 | +0.091 | +0.097 | +0.004 | +0.107 | **+0.107** | 1.175 |
| 48 kHz | 5 ms | +0.022 | +0.001 | +0.011 | +0.008 | +0.002 | +0.000 | +0.021 | **+0.022** | 0.252 |
| 48 kHz | 20 ms | +0.005 | +0.000 | +0.000 | +0.003 | +0.000 | -0.000 | +0.005 | **+0.005** | 0.064 |
| 96 kHz | 1 ms | +0.179 | +0.003 | +0.053 | +0.037 | +0.027 | +0.002 | +0.097 | **+0.179** | 0.614 |
| 96 kHz | 5 ms | +0.036 | +0.000 | +0.001 | +0.003 | +0.001 | -0.000 | +0.013 | **+0.036** | 0.127 |
| 96 kHz | 20 ms | +0.009 | +0.000 | +0.000 | +0.001 | +0.000 | -0.000 | +0.001 | **+0.009** | 0.032 |

The worst case is always a tone near Nyquist, where any gain motion moves energy past Nyquist; the overshoot
falls as 1 / (L + 1), as the analysis predicts, and stays 3.4 to 12.8 times below the bound. What the claim
covers: the output's Annex 2 true peak exceeds the ceiling by at most the declared bound on material like these
families. What it does not cover: the continuous peak between the detector's points, which the Annex 2 method
itself under-reads by up to 0.57 dB (44.1 kHz family) or 0.48 dB (48 kHz family) for content up to 20 kHz
(docs/LOUDNESS_METERING.md section 5.5), and signals built to defeat the first-order assumptions. A product
that needs a strict inter-sample margin, for example before lossy encoding, sets the ceiling lower by the
bound for its lookahead (EBU R 128 recommends -1 dBTP).

### 9.5 Design decisions

**9.5.1 The shape of the gain.** The lead's design: required gain, a minimum over the lookahead, a mean of
the same length, a release. Kept as specified, with the release placed before the mean: h = min(m, released)
feeds the running mean, so the mean also smooths the corner where a release begins, and the guarantee is
unchanged because every held value is still at most its hold. A two-stage mean (two averages of about half
the length, a C1 gain) would round the ramp's corners at the price of twice the steepest slope; it was not
built or measured.

**9.5.2 Release domain.**
- **A. Log2 units** (the attenuation decays exponentially in dB). **Chosen**: 63 % of 6, 20 or 40 dB returns
  in the same time (section 9.6), as the compressor's release does. It costs one `fastLog2` and one `fastPow2`
  per channel per frame while releasing; their errors never reach the guarantee, because the requirement
  itself is kept exactly whenever it binds, and the release value only ever lowers h through a minimum.
- **B. Linear gain** (1 - g decays exponentially). Cheaper, but the recovery time in dB depends on the depth:
  with a 50 ms setting the exact model recovers 63 % of 6, 20 and 40 dB in 42.5, 25.2 and 12.2 ms, so a deep
  reduction snaps back four times faster than a shallow one.
- **C. The whole path in dB.** One conversion at the end, but the minimum, the mean and the cap would then
  depend on the approximate conversions, and the guarantee would need a margin as large as their error.

**9.5.3 Guarantee arithmetic.**
- **A. A 2^-22 margin on the requirement and a cap at the delayed requirement.** **Chosen**: a proof in float
  (section 9.3) that does not depend on the running sum.
- **B. Rely on the running sum.** It re-adds its ring every L + 1 frames, which bounds the drift to about
  (L + 1) 2^-53 relative, but the proof would then carry that bound.
- **C. Clip the output at the ceiling.** Always exact, but it hides a failing gain path and distorts
  wherever it acts.

**9.5.4 Lookahead changes.** Fixed at prepare, with the detection. A crossfade between two delays (the
compressor's approach) would not keep the guarantee: the faded audio mixes samples whose gains were aligned
to different delays, so both gain paths would have to run through the fade. A changed lookahead also
changes the latency, which hosts rarely accept while playing. A product changes it by preparing again.

**9.5.5 True-peak detection.**
- **A. The Annex 2 reading, extended to bind the next sample's gain.** **Chosen**. The extension removes the
  first-order error of the interpolated gain (section 9.4); on the first six families the worst overshoot
  fell from 0.332 / 0.166 / 0.228 dB to 0.285 / 0.112 / 0.179 dB at 1 ms (44.1 / 48 / 96 kHz), from 0.068 /
  0.034 / 0.045 to 0.059 / 0.022 / 0.036 dB at 5 ms, and from 0.017 / 0.008 / 0.011 to 0.014 / 0.005 / 0.009 dB
  at 20 ms.
- **B. The reading alone.** The numbers before the extension, above.
- **C. Apply the gain at the oversampled rate.** Returning to the base rate needs a decimation filter, whose
  own ringing re-creates inter-sample peaks, at several times the cost.
- **D. A hidden extra margin.** It would misstate the ceiling; a product lowers the ceiling itself, knowing the
  declared bound.

**9.5.6 Linking.**
- **A. Every channel's own gain path, and the smallest gain for all.** **Chosen**. Any mix between a channel's
  own gain and the smallest never exceeds the own, so the guarantee holds at every point of the link glide,
  and switching Off and Max is click-free (section 9.6). It costs a gain path per channel even when linked.
- **B. One path on the largest channel peak.** Cheaper when linked, but switching to Off would find the
  per-channel holds empty and let peaks through, unless they ran all along anyway.
- **Mean** is not offered: a gain from the mean of the channels cannot keep the loudest channel under the
  ceiling.

**9.5.7 The peak window's coverage rule.** Unchanged. The limiter prepares each window at L + 1 and never
changes its length, so the rule about lengthening never applies; after `reset()` an empty window reads
+infinity, the identity of the minimum, which is exactly a history of silence.

### 9.6 Other measurements

| Test | Result |
|---|---|
| `dsp_lookahead_limiter_impulse_lands_at_the_reported_latency` | SamplePeak and TruePeak, 44.1, 48, 96 and 192 kHz, 1, 5 and 100 ms: each channel's impulse lands at `latency()` with its exact value, zeros elsewhere; `detectorLatency()` is 24 below 176.4 kHz and 0 at 192 kHz |
| `dsp_lookahead_limiter_silence_gives_zeros_and_material_under_the_ceiling_passes_bit_exactly` | both modes, both links: silence gives zeros and zero readings; a -3 dBFS tone and -20 dBFS noise under a -1 dB ceiling leave delayed and otherwise bit for bit |
| `dsp_lookahead_limiter_output_is_bit_identical_for_every_block_partition` | both modes, settings changes of ceiling, release and link (two of them 17 frames apart): eight block plans plus in-place and crossed buffers, 20 of 20 identical |
| `dsp_lookahead_limiter_reset_restores_the_output_of_a_fresh_instance` | both modes: a used instance, reset, renders what a fresh one renders |
| `dsp_lookahead_limiter_prepare_validates_and_a_failure_keeps_the_state` | nine invalid configurations fail and leave the output identical to an untouched twin; a new preparation keeps the settings and changes the latency |
| `dsp_lookahead_limiter_settings_clamp_and_the_ceiling_converts_exactly` | NaN and out-of-range settings clamp; Mean counts as Max; ceilings -60 to +12 dB in 0.1 dB steps within 1.2e-15 of 10^(dB/20) |
| `dsp_lookahead_limiter_non_finite_samples_count_as_silence` | NaN and infinities give the same output as zeros, bit for bit; -3e38 input stays finite and under the ceiling |
| `dsp_lookahead_limiter_link_max_gives_every_channel_the_smallest_gain_and_off_keeps_them_apart` | identical channels identical in both links; +6 dB left and -12 dB right under a 0 dB ceiling: Off gives gains 0.4999999 and 1 (the right channel bit for bit), Max 0.4999999 on both |
| `dsp_lookahead_limiter_automation_is_click_free_and_obeys_the_ceiling_each_sample_was_read_with` | ceiling -1, -12, 0, -6, -3 dB, release 50, 5, 500 ms, link Max, Off, Max, on tones 6 dB over: no clicks (worst ratio 1.62 automated, 1.42 steady) and no sample over the ceiling of the frame that read it, in both modes |
| `dsp_lookahead_limiter_readings_report_the_current_and_block_maximum_reduction` | 12.04 dB current and block maximum within 1e-4 dB; the block maximum persists through a zero-frame call; the reading returns to exactly 0 once the release snaps |
| `dsp_lookahead_limiter_processing_is_realtime_safe` | both modes: reset, settings, 64 blocks and readings under the guard |

Release (`dsp_lookahead_limiter_release_recovers_63_percent_of_the_decibels_at_its_time_constant_from_any_depth`):
DC 6, 20 or 40 dB over a 0 dB ceiling for 0.25 s, then -6 dBFS, 5 ms of lookahead; the time for the
attenuation in dB to fall to 1/e of its value, from the first quiet output sample. The mean delays the
exponential by half its length, so the expectation is tau + L / 2.

| Rate | Release | 6 dB | 20 dB | 40 dB | tau + L / 2 | Linear-gain model (6 / 20 / 40 dB) |
|---|---|---|---|---|---|---|
| 44.1 kHz | 50 ms | 52.521 ms | 52.509 ms | 52.491 ms | 52.506 ms | 42.47 / 25.25 / 12.18 ms |
| 44.1 kHz | 200 ms | 202.510 | 202.507 | 202.502 | 202.506 | 162.27 / 93.40 / 41.11 |
| 48 kHz | 50 ms | 52.516 | 52.503 | 52.485 | 52.500 | 42.46 / 25.24 / 12.17 |
| 48 kHz | 200 ms | 202.504 | 202.501 | 202.496 | 202.500 | 162.26 / 93.39 / 41.10 |
| 96 kHz | 50 ms | 52.516 | 52.503 | 52.485 | 52.500 | 42.46 / 25.24 / 12.17 |
| 96 kHz | 200 ms | 202.504 | 202.501 | 202.496 | 202.500 | 162.26 / 93.39 / 41.10 |

Every measured gain curve stays within 1.7e-6 dB of an exact double model of section 9.2, and every 63 %
time within 1.5 samples of tau + L / 2 (the linear mean of a log-domain curve is very slightly faster at
depth).

### 9.7 Cost

`keel_dsp_bench`, Release, stereo, 512 frames at 48 kHz, 5 ms of lookahead, a -12 dB ceiling under a level
swinging 30 dB twice a second. These come from the same pinned, quiet runs as section 8, with the first MSVC round
in the baselines and 0 allocations per call in the Guarded file. The detector row is from the 2026-09-16 run of
docs/LOUDNESS_METERING.md section 6.

| Row | MSVC, rounds 1 / 2 | clang-cl | Budget (MSVC / clang-cl) |
|---|---|---|---|
| `dsp_lookahead_limiter_48k_stereo_512_sample_peak` | 14.7 / 14.65 µs | 10.4 µs | 0.14 % / 0.10 % |
| `dsp_lookahead_limiter_48k_stereo_512_true_peak` | 40.9 / 41.1 µs | 35.6 µs | 0.38 % / 0.33 % |
| `dsp_true_peak_48k_stereo_512` (the detector alone) | 22.2 µs | 18.5 µs | 0.21 % / 0.17 % |

In TruePeak mode about half of the limiter's time is the detector's 48-tap interpolation of three points per
sample.

### 9.8 Limits

- The true-peak bound is first-order and checked on seven families; tones near Nyquist are the worst case and
  signals built against its assumptions could exceed it. The continuous peak between Annex 2 points is
  under-read by up to 0.57 dB (docs/LOUDNESS_METERING.md section 5.5).
- Lookahead and detection are fixed per preparation.
- When the ceiling moves, a sample obeys the ceiling of the frame that read its peak; in TruePeak mode that
  frame is 24 frames after the sample entered, so a rising ceiling applies to samples up to 24 frames early.
- The attack is a linear ramp of L + 1 frames with corners at both ends; every peak, even one sample long,
  costs L + 1 frames of its full reduction, and a short release on low frequencies lets the gain follow the
  waveform (distortion), as in any peak limiter.
- Link Mean is not offered; link Max costs a gain path per channel.
- Memory per channel at the extremes (100 ms at 768 kHz): about 2.5 MB (audio ring 0.5 MB, gain rings 1 MB,
  peak window 1 MB).
- Readings are per `process` call and come from the applied gains, link included.
- Scalar code; measured on one Windows machine with MSVC and clang-cl.

## 10. Limits of the compressor and its building blocks

The limiter's own limits are in section 9.8.


- Feed-forward compression only: no feedback topology, program-dependent release, automatic makeup,
  parallel (dry/wet) mix or expansion and gating curves. A gate or expander would add its own curve; the
  detector and the peak window already serve it.
- Peak detection reads sample peaks; the key has no true-peak option (the limiter slice adds one).
- The output is not limited: makeup and fast material can exceed 0 dBFS, and at +48 dB of makeup inputs
  beyond about 1e36 overflow to infinity.
- A lookahead change crossfades two delayed copies, a brief comb filter; hosts rarely accept a latency
  change during playback.
- A time-constant change while the reduction moves changes its slope at the tick; the automation test
  changes both times without a flag, but the unit does not glide them.
- Mean linking weights every channel equally (no surround weights such as BS.1770's); key channels beyond
  the channel count are not read.
- Readings are per `process` call; a product that splits host blocks combines them itself.
- Denormal safety relies on the caller's `rt::DenormalGuard`; without it a long silence lets the detector
  states decay through the subnormal range slowly.
- Scalar code; the cost is well inside budget for stereo, and a 64-channel unlinked instance scales
  linearly. A SIMD version would need its own equivalence test.
- Measured on one Windows machine with MSVC and clang-cl; macOS, Linux and ARM have not run these tests.

## 11. Reproduce

```
cmake --preset win-msvc -B <tree>
cmake --build <tree> --config Guarded --target keel_dsp_tests keel_dsp_bench
<tree>/Guarded/keel_dsp_tests.exe --filter dsp_peak_window
<tree>/Guarded/keel_dsp_tests.exe --filter dsp_gain_reduction_curve
<tree>/Guarded/keel_dsp_tests.exe --filter dsp_level_detector
<tree>/Guarded/keel_dsp_tests.exe --filter dsp_linked_compressor
<tree>/Guarded/keel_dsp_tests.exe --filter dsp_lookahead_limiter
cmake --build <tree> --config Release --target keel_dsp_bench
<tree>/Release/keel_dsp_bench.exe --filter dsp_l --json <file> --min-seconds 1
```

The same with `win-clangcl` (whose Guarded configuration also checks `KEEL_RT` with `-Wfunction-effects`).

## 12. Sources

- D. Giannoulis, M. Massberg and J. D. Reiss, "Digital Dynamic Range Compressor Design - A Tutorial and
  Analysis", Journal of the Audio Engineering Society 60(6), 399-408, 2012: the soft-knee curve
  (equation 4), the detector forms (equations 13-19) and the comparison of detector placements.
- D. Lemire, "Streaming Maximum-Minimum Filter Using No More than Three Comparisons per Element", Nordic
  Journal of Computing 13(4), 328-339, 2006: the monotonic wedge.
- R. Bristow-Johnson, "Cookbook formulae for audio EQ biquad filter coefficients": the high-pass response
  the key filter reproduces.
- A. Simper, "Linear Trapezoidal Integrated State Variable Filter" (Cytomic technical paper, 2013): the
  state-variable form `dsp::svfTick` implements.
- M. van Herk (1992) and J. Gil and M. Werman (1993): the block running-extremum algorithm considered in
  section 6.9.
- ITU-R BS.1770-5 (11/2023), Annex 2: the true-peak method the limiter's TruePeak mode reads with
  (implemented in `dsp::TruePeakDetector`, docs/LOUDNESS_METERING.md).
- EBU R 128 (2020): the -1 dBTP maximum true-peak level recommended for programmes.
- Keel: docs/DSP_DESIGN.md section 1 (conventions, smoothing, denormals), docs/REALTIME_SAFETY.md (RS-7,
  RS-11, RS-12b), docs/ALGORITHMIC_REVERB.md (the control grid this unit shares).


