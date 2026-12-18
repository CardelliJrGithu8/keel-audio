# Loudness and true-peak metering

Two DSP units, 2026-09-14: `dsp::LoudnessMeter` with `dsp::KWeighting`
(keel/dsp/include/keel/dsp/loudness.hpp, keel/dsp/src/loudness.cpp and the gating histogram in
keel/dsp/include/keel/dsp/detail/loudness_histogram.hpp) measures ITU-R BS.1770-5 loudness with the
EBU R 128 measures; `dsp::TruePeakDetector<Sample>` (keel/dsp/include/keel/dsp/true_peak.hpp,
keel/dsp/src/true_peak.cpp) estimates true-peak level with the semantics of BS.1770-5 Annex 2.

Every figure below comes from a test or a benchmark named next to it, measured on this machine
(Intel Core i9-14900HX, Windows 11 26200) in the MSVC 19.44 Guarded build unless stated otherwise; the
clang-cl 22.1.8 Guarded build passes the same assertions. The tests print their tables:
`keel_dsp_tests --filter dsp_loudness` and `--filter dsp_true_peak`. Numbers that follow from geometry
or algebra rather than from a run are marked *derived*.

## 1. Sources

| Document | Version | Used for |
|---|---|---|
| ITU-R BS.1770-5, *Algorithms to measure audio programme loudness and true-peak audio level*, <https://www.itu.int/rec/R-REC-BS.1770> (PDF: <https://www.itu.int/dms_pubrec/itu-r/rec/bs/R-REC-BS.1770-5-202311-I!!PDF-E.pdf>) | 11/2023 | Annex 1: Tables 1 and 2 (K-weighting at 48 kHz), equations (1) to (7) (mean square, loudness, gating), Table 3 (channel weights); Annex 2 and its Attachment 1 (true peak, the under-read table) |
| EBU Tech 3341, *Loudness Metering: 'EBU Mode' metering to supplement EBU R 128 loudness normalization*, <https://tech.ebu.ch/docs/tech/tech3341.pdf> | V4, November 2023 | Sections 2.1 to 2.6 and 2.10 (time scales, maxima, gate, start/pause/reset, true-peak tolerances, LFE), Table 1 (minimum-requirement signals 1 to 23) |
| EBU Tech 3342, *Loudness Range: a measure to supplement EBU R 128 loudness normalization*, <https://tech.ebu.ch/docs/tech/tech3342.pdf> | V4, November 2023 | Section 3.1 (gates, percentiles), Table 1 (signals 1 to 6), the percentile rounding of the section 5 listing |
| EBU R 128, *Loudness normalisation and permitted maximum level of audio signals*, <https://tech.ebu.ch/docs/r/r128.pdf> | V5, November 2023 | The measures a meter reports; the ±0.3 dB true-peak measurement tolerance |

All four were downloaded and read on 2026-09-14; the copies are not in the repository. No other
implementation's code, API, tables or structure was consulted. The Kaiser window uses `dsp::besselI0`
from halfband.hpp, as the half-band and rate-conversion designs do.

## 2. K-weighting

### 2.1 The fit

BS.1770-5 publishes both pre-filter stages only as biquad coefficients at 48 kHz and asks other rates
for "the same frequency response". Each stage is taken as the bilinear transform of one continuous-time
second-order section

    H(s) = (Vh s^2 + Vb s / Q + Vl) / (s^2 + s / Q + 1),   s normalised to the corner w0,

with s = (1 / K)(1 - z^-1) / (1 + z^-1) and K = tan(pi f0 / fs), which prewarps the corner. Clearing
denominators gives, with D = 1 + K / Q + K^2,

    b0 = (Vh + Vb K / Q + Vl K^2) / D     a1 = 2 (K^2 - 1) / D
    b1 = 2 (Vl K^2 - Vh) / D              a2 = (1 - K / Q + K^2) / D
    b2 = (Vh - Vb K / Q + Vl K^2) / D

Five coefficients and five parameters, and the map inverts in closed form: z = 1 and z = -1 evaluate the
prototype at s = 0 and s = infinity, and the s term is the only odd one, so

    K^2 = (1 + a1 + a2) / (1 - a1 + a2)          Vl = (b0 + b1 + b2) / (1 + a1 + a2)
    Q   = K (1 - a1 + a2) / (2 (1 - a2))         Vh = (b0 - b1 + b2) / (1 - a1 + a2)
    f0  = fs / pi * atan(K)                      Vb = (b0 - b2) / (1 - a2)

The "fit" is therefore exact, with no residual and no optimiser. Applied to Tables 1 and 2
(`dsp_loudness_k_weighting_design_reproduces_the_published_48k_coefficients`, which performs the
inversion independently and compares it with the constants in `KWeighting`):

| Stage | f0 (Hz) | Q | Vh | Vb | Vl |
|---|---|---|---|---|---|
| 1, shelf | 1681.9744509555 | 0.707175236955 | 1.584864701131 (+3.9998 dB) | 1.258720930233 | 1 + 8.0e-15 |
| 2, high-pass | 38.1354708761 | 0.500327037325 | 1.004994898715 (+0.0433 dB) | 0 | 0 |

`KWeighting::design(48000)` reproduces all ten published coefficients within 4.4e-16 (required: 1e-6).
The unit stores Vl = 1 exactly for the shelf. Two properties of the published filters are kept on
purpose:

- The shelf is not the common shelf with Vb = sqrt(Vh): Vb / sqrt(Vh) - 1 = -1.5e-4. With Vb = sqrt(Vh)
  and Vl = 1 the 48 kHz b0 misses the table by 2.6e-5 (measured, same test), so a three-parameter model
  cannot meet 1e-6.
- Stage 2's numerator is the unscaled [1, -2, 1], so its passband gain is 1.005 (+0.043 dB). The
  constant -0.691 of equation (2) is calibrated against the filters as published, so the gain stays.

### 2.2 Other sample rates

- **A. The 48 kHz coefficients only**, resampling or refusing other rates. Rejected: a plug-in meters
  at the host's rate, and a resampler costs more than the meter and adds error of its own.
- **B. Exact inversion, then the bilinear transform with each corner prewarped. Chosen.** At 48 kHz it
  is the Recommendation's filter; at every rate it is the same prototype seen through the transform the
  published filter itself uses.
- **C. A magnitude-matched design per rate** (an optimiser fitted to the 48 kHz response, or extra
  sections to undo the warping). It would track the 48 kHz response more closely at low rates, but needs
  an optimiser or more state, and B is already within 0.01 dB of the 48 kHz filter at 44.1 kHz and above.

`dsp_loudness_k_weighting_follows_the_prototype_at_every_rate` evaluates the design at 20, 40, 100,
300, 997, 1500, 2000, 3000, 5000, 8000, 12000, 16000 and 20000 Hz (those at or below 0.4535 fs). It
first checks the transform itself: the design equals the prototype at the prewarped frequency
f0 tan(pi f / fs) / tan(pi f0 / fs) within 1.8e-9 dB, inside the evaluation's rounding allowance
(at most 3.5e-7 dB, the 38 Hz high-pass near z = 1 at 192 kHz). The requirement, declared before the
first run, is 0.1 dB from both references at 44.1 kHz and above; lower rates are printed, not asserted.

| Rate (Hz) | Worst difference from the prototype (dB) | Worst difference from the published 48 kHz filter (dB) |
|---|---|---|
| 8000 | 0.2151 | 0.2082 |
| 16000 | 0.0693 | 0.0613 |
| 22050 | 0.0373 | 0.0293 |
| 32000 | 0.0179 | 0.0099 |
| 44100 | 0.0095 | 0.0015 |
| 48000 | 0.0080 | 0.0000 |
| 88200 | 0.0024 | 0.0056 |
| 96000 | 0.0020 | 0.0060 |
| 192000 | 0.0005 | 0.0075 |

## 3. True-peak interpolator

### 3.1 Requirement and design

Declared before measuring: up to 20 kHz at 44.1 kHz (0.4535 fs), every oversampled point within
0.01 dB of an ideal fractional delay and images at least 60 dB down.

The prototype at the oversampled rate is h(i) = sinc((i - c) / M) w((i - c) / c) for i in [0, M N],
c = M N / 2, M the factor, N the taps per point and w a Kaiser window. The cutoff at the input Nyquist
frequency makes it a Nyquist filter: h(c) = 1 and h(c + k M) = 0 for k != 0, so the oversampled point
that coincides with an input sample is that sample, delayed by N / 2 samples. Only the M - 1 points
between samples need taps; each row is scaled to unit DC gain. The factor follows Annex 2: 4 below
88.2 kHz, 2 below 176.4 kHz, 1 (no filter, no delay) from there on.

`dsp_true_peak_interpolator_candidates_and_the_chosen_design` measures candidates at 4x: the largest
magnitude deviation of any point from an ideal delay and the largest complex error, both up to
0.4535 fs, and the prototype's largest response in the image bands from 0.5465 fs.

| Taps per point | Kaiser beta | Max deviation (dB) | Max complex error (dB) | Images (dB) | Latency (samples) |
|---|---|---|---|---|---|
| 12 | 4.0 | 4.2084 | -8.3 | -14.3 | 6 |
| 16 | 4.0 | 2.3343 | -12.6 | -18.5 | 8 |
| 24 | 4.0 | 0.4535 | -25.9 | -31.6 | 12 |
| 32 | 4.0 | 0.1083 | -38.0 | -44.5 | 16 |
| 40 | 5.5 | 0.0235 | -51.4 | -57.6 | 20 |
| 48 | 5.0 | 0.0228 | -51.6 | -57.6 | 24 |
| **48** | **7.0** | **0.0050** | **-64.8** | **-71.4** | **24** |
| 48 | 8.0 | 0.0412 | -46.5 | -52.5 | 24 |

The beta for each length came from a scratch scan of 4.0 to 8.0 in 0.5 steps before the test was
written; the table keeps the best value per length and, at 48 taps, its neighbours. The chosen design,
48 taps per point with beta 7, measures 0.0050 dB, -64.8 dB and images at -71.4 dB (4x) and -70.8 dB
(2x). Its delay is 24 input samples at 44.1 to 176.4 kHz, none above.

### 3.2 Options

- **A. A short interpolator of the length Annex 2's example uses** (order 48, 4 phases, 12 taps per
  phase). The Annex's own coefficients were not measured here; at that length no candidate above comes
  near the requirement (12 taps: 4.2 dB at 0.4535 fs).
- **B. Kaiser-windowed Nyquist sinc, 48 taps per point. Chosen:** meets the requirement, is exact on the
  input samples, has a whole-sample delay a lookahead limiter can match, and needs no optimiser.
- **C. An equiripple (Parks-McClellan) design.** It would meet the same requirement with fewer taps, but
  needs an optimiser in the tree and gives up the exact-sample property unless constrained. Rejected for
  now; section 6 gives the cost it would reduce.
- **D. Refining the peak between oversampled points** (a parabola or a local sinc search). It would
  remove most of the geometric under-read of section 5.5, but the reading would no longer be the
  Annex 2 quantity that other meters report and that Tech 3341 tests. Rejected; possible later as a
  separate reading.

### 3.3 Semantics

`tick(channel, x)` returns the largest magnitude among the oversampled points that x completes, at
times n - latency() + p / factor() for p in [0, factor()); `process` returns the largest reading of a
run. Channels are independent; state advances one input sample at a time. A non-finite input reads
+infinity for its own tick and enters the history as zero, so later readings stay finite. Float and
double samples are supported; the arithmetic uses the sample type, and the float and double editions
agree within 1.9e-7 on the partition test's signal (bound 2.3e-5 from float rounding).

## 4. Loudness meter

### 4.1 Time grid

Everything runs on an absolute grid counted from `reset()`: a hop of H = round(fs / 10) frames, split
into ten slices with boundaries at floor((k H + 5) / 10), so that any ten consecutive slices are exactly
one hop. Momentary loudness is the mean square of the last 40 slices (400 ms), short-term of the last
300 (3 s); both, and their maxima, are evaluated at every slice boundary. Every hop boundary also closes
a 400 ms gating block (75 % overlap) and takes one short-term value for the loudness range (10 Hz, the
rate Tech 3342 requires). The window sums are recomputed from the stored slice energies, oldest first,
at every boundary; there are no running sums.

Choice of the evaluation step:

- **A. Every 100 ms hop.** *Derived:* for Tech 3341 case 13 (a 400 ms tone after i x 20 ms of silence)
  the best 100 ms-aligned window covers 380 ms of the tone at i = 1 and 360 ms at i = 2 or 3, reading
  max M = -23.22 and -23.46 LUFS against -23.0 +-0.1. Case 14 fails the same way. Rejected.
- **B. Every 10 ms slice. Chosen.** A 400 ms window then misses a 400 ms tone by at most 5 ms wherever it
  starts, 10 log10(395 / 400) = -0.055 dB (*derived*); cases 13 and 14 measure 0.0064 LU at worst
  (section 5.1). The cost is at most 340 additions per slice.
- **C. Every sample.** Exact alignment, but either a running sum, which drifts (subtracting a loud past
  leaves residue, so silence would stop reading negative infinity), or a per-sample ring of squared
  samples per channel (19200 values per channel for the momentary window at 48 kHz). Rejected.

The block length is exact at every rate that is a multiple of 10 Hz and within 2 frames of 400 ms
otherwise. Readings between two calls are those of the last slice boundary, so they are bit-identical
for every block partition (section 5.3).

### 4.2 Integrated loudness and loudness range in bounded memory

Gating blocks (above -70 LUFS) and short-term values (at or above -70 LUFS) go into two histograms of
10000 bins of 0.01 LU from -70 LUFS; the last bin also holds everything above +30 LUFS. Each bin keeps
the exact sum of its energies and their count, and each group of 100 bins keeps the same totals. A
histogram is 161 616 bytes; a stereo meter owns 325 728 bytes in all (measured through `memoryBytes()`),
48 bytes of which are per channel.

**Gate rule.** A gate at threshold T counts every bin above the bin holding T, and that bin as a whole
when the mean of its energies passes the gate (BS.1770-5: strictly above; Tech 3342: at or above). When
the bin holds a single level the mean decides exactly; otherwise only blocks within 0.01 LU of T can land
on the wrong side.

**Bound for the integrated loudness.** Let N be the number of blocks the exact gate keeps, mu their mean
energy, and m the number of blocks in the threshold's bin. Every such block lies within 0.01 LU of the
threshold, which is 10 LU below the absolute-gated mean and therefore below mu. Excluding m kept blocks
of energies e gives mu' / mu = (1 - sum e / (N mu)) / (1 - m / N), between 1 and 1 / (1 - m / N);
including m blocks that should not count gives mu' / mu = (1 + sum e / (N mu)) / (1 + m / N), between
1 / (1 + m / N) and 1. Hence

    |I_histogram - I_exact| <= -10 log10(1 - m / N)  LU,

which stays within 0.1 LU whenever at most 2.28 % of the kept blocks share the threshold's bin
(*derived*). Programme material spreads its blocks over tens of LU; the adversarial cases in
section 5.4 have to place thousands of blocks within 0.003 LU of the threshold to move the result.

**Loudness range.** The percentile ranks are Tech 3342's round((n - 1) p / 100 + 1) for p = 10 and 95,
in integer arithmetic. Each rank reads the mean loudness of the bin that holds it, within 0.01 LU of the
exact value, so the range is within 0.02 LU when the gate bin decides exactly; a mixed gate bin can
shift the ranks by up to its count, and the tests add that shift's effect to the bound.

Options:

- **A. Keep every block and short-term value.** Exact, but each of the two lists grows by 8 bytes per
  100 ms (288 KB per hour) without limit: the audio thread would need an allocation or a cap. Rejected.
- **B. Fixed histograms with exact per-bin energy sums. Chosen:** bounded memory, exact energy sums,
  error confined to one bin, with a closed-form bound.
- **C. Histograms of counts, using bin centres as values.** Rejected: each block's energy would be off by
  up to 0.005 LU before any gate, and exact sums cost only 8 bytes per bin.

For the queries: a flat scan touches up to 10000 entries per reading (a product that reads once per
512-frame block at 48 kHz would scan nearly a million entries per second per meter); computing the
results inside `process` at every hop would put the same work into one callback, aligned across meters
reset together; a Fenwick tree answers in O(log n) with more code. **Chosen:** two levels of totals, at
most 300 entries per reading and two additions per hop in `process`.

### 4.3 Weights, integration control, silence, invalid input, denormals

- **Channel weights** (BS.1770-5 Table 3) default to 1.0; a product sets 1.41 for surrounds and 0 for an
  LFE (Tech 3341 section 2.10: the LFE is not measured). A weight applies at every slice boundary to that
  slice's energy.
- **Integration control** implements Tech 3341 section 2.2: `resetIntegration()` restarts the integrated
  loudness, the range and the maxima together (section 2.1 resets the maxima with the integration);
  `setIntegrationEnabled(false)` is stand-by and `true` continues. Only windows that start at or after
  the next slice boundary contribute, so a block never mixes audio from before a restart or a pause.
  `readings().integrationSeconds` lets a product flag the range as unsettled for its first 60 s.
- **Silence** reads negative infinity for every measure that has only silent windows; each reading is
  negative infinity until defined (the header lists when).
- **Non-finite input** makes the momentary and short-term readings NaN (or +infinity) until their
  windows have passed it. It never reaches the integrated loudness, the range or the maxima, and the
  filters restart from zero at the next hop.
- **Denormals.** A second-order recursion fed with silence can settle into a limit cycle among the
  smallest subnormal values when the caller has no flush-to-zero; at every hop the meter zeroes filter
  states below 1e-100 (a signal near -2000 dBFS). With `rt::DenormalGuard`, which every Keel realtime
  entry point installs, states reach zero by themselves and this changes nothing.

## 5. Accuracy

### 5.1 EBU Tech 3341, minimum requirements

Signals are generated in `keel/dsp/tests/loudness_compliance_test.cpp` as Table 1 defines them: a 1 kHz
tone at 48 kHz, in phase on both channels, levels as per-channel peak dBFS, phase continuous across
segments (every duration is a whole number of periods, so level changes fall on zero crossings); the
meter is reset before each measurement.

| Case | Signal | Expected | Measured |
|---|---|---|---|
| 1 | 20 s at -23 dBFS | M, S, I = -23.0 +-0.1 | -22.993, -22.993, -22.993 |
| 2 | 20 s at -33 dBFS | M, S, I = -33.0 +-0.1 | -32.993, -32.993, -32.993 |
| 3 | 10 s -36, 60 s -23, 10 s -36 | I = -23.0 +-0.1 | -23.014 |
| 4 | 10 s -72, 10 s -36, 60 s -23, 10 s -36, 10 s -72 | I = -23.0 +-0.1 | -23.014 |
| 5 | 20 s -26, 20.1 s -20, 20 s -26 | I = -23.0 +-0.1 | -22.979 |
| 6 | 5.0: L, R -28; C -24; Ls, Rs -30 (weights 1.41) | I = -23.0 +-0.1 | -23.016 |
| 9 | (1.34 s -20, 1.66 s -30) x 5 | S = -23.0 +-0.1 after 3 s | worst deviation 0.0137 LU, every 10 ms |
| 10 | 20 files: i x 0.15 s silence, 3 s -23, 1 s silence | max S = -23.0 +-0.1 | worst 0.0067 LU |
| 11 | one file: i x 0.15 s silence, 3 s at -38 + i, 3 - i x 0.15 s silence | successive max S +-0.1 | worst 0.0067 LU |
| 12 | (0.18 s -20, 0.22 s -30) x 25 | M = -23.0 +-0.1 after 1 s | worst deviation 0.0396 LU, every 10 ms |
| 13 | 20 files: i x 20 ms silence, 400 ms -23, 1 s silence | max M = -23.0 +-0.1 | worst 0.0064 LU |
| 14 | one file: i x 20 ms silence, 400 ms at -38 + i, 400 - i x 20 ms silence | successive max M +-0.1 | worst 0.0064 LU |

Tests: `dsp_loudness_ebu_tech_3341_cases_1_to_6`, `..._short_term_cases_9_to_11`,
`..._momentary_cases_12_to_14`. The 1 kHz tones read 0.007 LU above nominal; BS.1770-5 calibrates its
-0.691 at 997 Hz, which is the likely cause (not separately measured). Cases 7 and 8 are recorded
programmes the document does not define as signals and are not tested here.

### 5.2 EBU Tech 3342, loudness range

| Case | Signal (stereo 1 kHz, 20 s per segment) | Expected | Measured once | Measured repeated twice |
|---|---|---|---|---|
| 1 | -20, -30 dBFS | 10 +-1 LU | 10.000 | 10.000 |
| 2 | -20, -15 dBFS | 5 +-1 LU | 5.000 | 5.000 |
| 3 | -40, -20 dBFS | 20 +-1 LU | 20.000 | 20.000 |
| 4 | -50, -35, -20, -35, -50 dBFS | 15 +-1 LU | 15.000 | 15.000 |

Test: `dsp_loudness_ebu_tech_3342_loudness_range_cases_1_to_4`. Cases 5 and 6 are recorded programmes
and are not tested.

### 5.3 Determinism and sample rates

- `dsp_loudness_readings_are_identical_under_every_block_partition`: a 12 s stereo programme at 48 kHz
  and at 11025 Hz (uneven slices) under blocks of 1, 7, 480, 512, 4410 and 65536 frames, a plan with
  zero-length calls and a random plan. After every call all six readings equal, bit for bit, those of a
  reference that stopped exactly on each slice boundary; the double overload reads the same values.
- `dsp_loudness_reset_restores_a_fresh_meter_and_keeps_weights`: after `reset()` a used meter reads
  exactly what a fresh one reads; weights survive.
- `dsp_loudness_readings_agree_across_sample_rates`: one continuous programme (tones from 45 Hz to
  15 kHz under 19 dB triangular envelopes, a faded silent passage) sampled at 44.1, 48, 96 and 192 kHz,
  compared at identical instants every 100 ms (requirement 0.1 LU):

| Rate against 48 kHz | M | S | I | LRA | Maxima |
|---|---|---|---|---|---|
| 44.1 kHz | 0.0009 | 0.0008 | 0.0003 | 0.0005 | 0.0005 |
| 96 kHz | 0.0038 | 0.0034 | 0.0014 | 0.0021 | 0.0022 |
| 192 kHz | 0.0053 | 0.0042 | 0.0018 | 0.0019 | 0.0028 |

An earlier version of this test switched the silent passage on and off abruptly and failed by up to
1.7 LU in the momentary readings: a single sample at the switching instant lands in a window whose sample
count scales with the rate. The meter was right; the signal was not the same content at every rate.

### 5.4 Gating in bounded memory

`dsp_loudness_histogram_gating_error_stays_inside_the_derived_bound` compares the histogram with the
exact equations over synthetic block energies; `dsp_loudness_hour_long_programme_keeps_its_memory_and_matches_exact_gating`
runs the meter itself.

| Distribution | Exact I (LUFS) | Error (LU) | Threshold-bin share m / N | Bound (LU) |
|---|---|---|---|---|
| 200 000 blocks, two populations over tens of LU | -18.578742 | 2.2e-4 | 4.3e-4 | 1.9e-3 |
| 10 000 loud blocks, 10 blocks 0.003 LU either side of the threshold | -0.693047 | -1.9e-3 | 1.0e-3 | 4.3e-3 |
| same, 100 blocks | -0.705596 | -1.9e-2 | 1.0e-2 | 4.3e-2 |
| same, 460 blocks | -0.777993 | -8.7e-2 | 4.5e-2 | 0.20 |
| same, 5000 blocks | -1.586129 | -0.72 | 0.40 | 2.2 |
| threshold bin holding a single level (8 cases) | | at most 9.5e-13 | | |

The loudness range of the 200 000-value distribution reads 21.48012 LU against 21.48136 exact (bound
0.032 LU). The hour-long programme runs at 8 kHz in stereo, hop-sized blocks, with a level random walk
over 57 LU and silent passages: integrated -16.525986 LUFS against -16.526615 exact over its 13279 gated
blocks (bound 3.9e-3 LU), range 24.75819 LU against 24.76267 exact (bound 0.048 LU), no realtime
violation reported by the guard during the whole hour and `memoryBytes()` unchanged. Other behaviour tests:
`dsp_loudness_integration_restarts_and_pauses_on_the_grid` (after a restart I, max M and max S read
-32.993, -32.991 and -32.993 LUFS for a -33 dBFS tone; a paused -13 dBFS passage leaves I at -22.993),
`dsp_loudness_silence_reads_negative_infinity`, `dsp_loudness_non_finite_input_never_reaches_the_integration`
(every reading back at -22.993 after a NaN or an infinity), `dsp_loudness_prepare_validates_and_lays_out_the_grid`
and `dsp_loudness_processing_is_realtime_safe`.

### 5.5 True peak

- `dsp_true_peak_reads_a_quarter_rate_sine_at_45_degrees_as_0_db` (Annex 2 Attachment 1's example):
  sample peak -3.0103 dB, true-peak reading -0.00013 dB in both editions.
- `dsp_true_peak_reads_the_two_harmonic_series_as_unity`: (2 / sqrt 3)(sin t + sin 3t / 6), whose
  continuous peak is exactly 1 at t = pi / 3, at 44.1, 48, 96 and 192 kHz with fundamentals of 50, 997,
  3000 and 6000 Hz and three phases: worst under-read 0.021 dB, worst over-read 0.0013 dB.
- `dsp_true_peak_ebu_tech_3341_cases_15_to_23`, signals as Table 1 defines them at 48 kHz (tolerance
  +0.2 / -0.4 dB): cases 15 to 18 (fs / 4, fs / 6, fs / 8 at 0.5 FFS and the stated phases, 10 ms
  raised-cosine fades) read -6.021 dBTP; case 19 (1.41 FFS) reads +2.984 dBTP. Cases 20 to 23 synthesise
  the fs / 6 tone with one inserted period of fs / 4 at 192 kHz, low-pass it (Kaiser-windowed sinc,
  2049 taps, beta 10, cutoff 0.45 fs, unit DC gain; the document does not specify the filter) and
  decimate from offsets 0 to 3: -0.152, -0.151, -0.151 and -0.151 dBTP, where the reconstruction of the
  same samples peaks at -0.117 dB.

**Under-read.** Annex 2 reads the largest oversampled point, so a crest between two points is missed.
For content up to 20 kHz the declared bound is the geometric miss of a sinusoid at 20 kHz,
20 log10 cos(pi 20 kHz / (factor fs)), plus 0.01 dB for the interpolator (every point within -60 dB of
an ideal delay, 20 log10(1 + 10^-3) = 0.0087 dB): 0.5731 dB for the 44.1 kHz family (44.1, 88.2,
176.4 kHz) and 0.4836 dB for the 48 kHz family. Over-reads are held to the interpolator's 0.01 dB.
`dsp_true_peak_under_read_stays_inside_the_declared_bound` measures three families against references
computed in double: *aligned tones*, steady tones whose period is a whole number of oversampled points
(they miss their crests by the same amount every period), 11 periods and 180 phases each; *swept tones*,
24 frequencies from 100 Hz to 20 kHz with 12 phases; and *bursts*, Kaiser-windowed (256 samples,
beta 12) at 10 carriers, 8 sub-sample positions and 4 phases, judged against the Whittaker-Shannon
reconstruction of the same samples. The references were checked first
(`dsp_true_peak_reference_reconstruction_recovers_a_windowed_tone`, 4.8e-4 dB).

| Rate (Hz) | Factor | Aligned tones: worst under (dB) at | Swept tones: worst under | Bursts: worst under at | Worst over (dB) | Bound (dB) |
|---|---|---|---|---|---|---|
| 44100 | 4 | 0.4358 at 17640 Hz | 0.0001 | 0.0678 at 10002 Hz | 0.0018 | 0.5731 |
| 48000 | 4 | 0.4358 at 19200 Hz | 0.0003 | 0.4107 at 19250 Hz | 0.0018 | 0.4836 |
| 88200 | 2 | 0.4358 at 17640 Hz | 0.0000 | 0.1302 at 9723 Hz | 0.0015 | 0.5731 |
| 96000 | 2 | 0.4358 at 19200 Hz | 0.0003 | 0.1293 at 13377 Hz | 0.0013 | 0.4836 |
| 176400 | 1 | 0.4359 at 17640 Hz | 0.0012 | 0.3374 at 17244 Hz | 0.0000 | 0.5731 |
| 192000 | 1 | 0.4359 at 19200 Hz | 0.0004 | 0.1810 at 12409 Hz | 0.0000 | 0.4836 |

The aligned worst case is a period of 10 oversampled points, 20 log10 cos(18 degrees) = -0.4358 dB: the
rectifier reads the negative crest too, and when a period has an odd number of points one of the two
crests always lies within a quarter of a step of a point, so the worst periods are even. The burst family
is a spot check of transients, not an exhaustive search. A first version of the burst reference searched
only near the largest samples; near Nyquist all samples of a crest can lie far below it, so that
reference under-estimated and the detector appeared to over-read by 0.11 dB. The reference now scans the
whole burst at 1/8 sample before refining.

## 6. Cost

keel/dsp/bench/loudness_bench.cpp, Release builds, measured 2026-09-16 on the Intel Core i9-14900HX with
`--min-seconds 1`, the harness pinned to the 16 performance-core logical processors and no build or
benchmark running beside it: the canary (`keel_rt_bench --filter spsc`) read 1.56 ns before the MSVC run,
and the total CPU load sampled just before each row group read 14 to 21 %. Each call processes 512 frames
at 48 kHz under `rt::DenormalGuard`; the signal is a different tone per channel under a slow level
change, cycled over 93 blocks. The MSVC rows are the ones in
`benchmarks/baselines/windows-x64-raptorlake-msvc-release.json`, and the Guarded file records 0
allocations per call for every row.

| Benchmark | MSVC 19.44 median (µs) | MSVC p99 (µs) | clang-cl 22.1.8 median (µs) | clang-cl p99 (µs) | Realtime budget, MSVC / clang-cl |
|---|---|---|---|---|---|
| `dsp_loudness_48k_stereo_512` | 2.86 | 3.11 | 2.66 | 3.07 | 0.027 % / 0.025 % |
| `dsp_loudness_48k_6ch_512` | 7.45 | 8.70 | 7.55 | 8.25 | 0.070 % / 0.071 % |
| `dsp_loudness_48k_stereo_512_with_readings` | 3.04 | 3.30 | 2.83 | 3.61 | 0.028 % / 0.026 % |
| `dsp_true_peak_48k_stereo_512` (float) | 22.20 | 24.10 | 18.50 | 20.80 | 0.208 % / 0.173 % |

A second MSVC run straight after the clang-cl one (canary 1.60 ns) read 2.56, 8.23, 2.73 and 20.90 µs:
rows of a few microseconds move by up to 12 % between runs on this machine, so compare them within one
run. From the medians: the meter costs about 2.8 ns per channel-sample in stereo and 2.4 ns with six
channels (MSVC), and one `readings()` per block adds 0.16 to 0.18 µs within a run (the difference of the
two stereo medians). The true-peak detector costs 22 ns (MSVC) and 18 ns (clang-cl) per channel-sample,
three rows of 48 products per input sample at 4x. A SIMD kernel (with the equivalence test the coding
standard requires) or a shorter equiripple interpolator (section 3.2) would reduce that; neither is part
of M65a. The 2026-09-15 measurement, taken while other work shared the machine, read up to 28 % slower
medians and p99s up to 2.4 times the median.

## 7. Limits

- **Recorded test programmes.** Tech 3341 cases 7 and 8, Tech 3342 cases 5 and 6 and the ITU-R BS.2217
  compliance material were not run; the EBU's downloadable 48 kHz signal files were not used, the
  signals were generated from the documents' definitions instead.
- **True-peak under-read** reaches 0.44 dB on steady tones and is bounded at 0.57 dB for content up to
  20 kHz (section 5.5). That is a property of Annex 2's reading at 4x (or 2x, or 1x at 176.4 kHz and
  above), not a filter defect: R 128's ±0.3 dB and Tech 3341's -0.4 dB tolerances hold for its test
  signals, not for every signal near 20 kHz. Content between 20 kHz and the input Nyquist frequency is
  outside the declared bound.
- **Rates below 44.1 kHz** are supported, but the K-weighting departs from the 48 kHz filter by up to
  0.21 dB at 8 kHz (section 2.2).
- **Histogram range.** Loudness above +30 LUFS is gated as if it were +30 LUFS (its energy is still
  summed exactly), so the integrated loudness keeps its bound only while the relative gate lies below
  +30 LUFS, and the range above that level is clamped.
- **The meter knows no channel layout.** Products set the weights (1.41 surrounds, 0 LFE).
- **Not provided:** BS.1771's IIR momentary variant, per-channel loudness, a dB conversion or display
  scale, and SIMD kernels (both units are scalar; the true-peak rows are written in four fixed lanes that
  a compiler may vectorise without changing results).
- **Platforms.** Built and tested with MSVC 19.44 and clang-cl 22.1.8 on Windows only; no macOS, Linux
  or DAW run.
