# Fixed-ratio sample-rate conversion

M56-C1 research and implementation, 2026-09-12. This slice supplies a reusable immutable
coefficient plan and a mono streaming converter for float/double. Sampler pitch integration,
time-varying ratios and additional quality modes are subsequent work.

## Predeclared experiment

Before measuring: require at most 0.01 dB passband magnitude error through 90% of the lower
Nyquist frequency and at least 100 dB stopband rejection from the lower Nyquist. The transition
is 90..100% of the lower Nyquist, not the entire audible band at every rate. Measure 44.1/48/96 kHz,
integer and non-integer ratios, and the supported 1/8 and 8x bounds. Require exact block-partition
replay, DC, impulse/edge/flush behavior, bounded storage and guarded processing. Report CPU and
lookahead without a speed claim or a comparison to another framework.

The original candidate uses 1024 interpolated fractional phases, double coefficients and
accumulation, a Kaiser-windowed sinc (beta 12), cutoff 94% of the lower Nyquist, and radius
ceil(96 / min(1, output/input)) input samples. Normalize every phase to unit DC gain. Integer
quotient/remainder timing avoids accumulated floating-point position error. Tests and measurements
determine whether this candidate passes; preserve failed hypotheses if it does not.

## Using the converter

Include `<keel/dsp/rate_converter.hpp>` and link `keel::dsp`. Prepare a
`RateConversionPlan` on Control, then bind one `RateConverter<float>` or `RateConverter<double>`
per channel. Plans are immutable while borrowed and have stable addresses (no copy/move).
All borrowers must be stopped before reprepare or destruction. Independent converters may read
one plan concurrently; each converter's mutable state has exactly one owner.

```cpp
keel::base::NonRealtime nrt;
keel::dsp::RateConversionPlan plan;
auto status = plan.prepare(nrt, 48000, 44100);
if (!status) { return; }
keel::dsp::RateConverter<float> converter;
status = converter.prepare(nrt, plan);
if (!status) { return; }
// input and output are non-overlapping spans in prepared storage.
const auto result = converter.process(input, output);
// Advance input by result.consumed; accept only output.first(result.produced).
// Retry the unconsumed input suffix before supplying the next source block.
```

A call may consume input without producing output during lookahead, or produce buffered output
without consuming input during upsampling. Empty output consumes nothing. Empty input can drain
already available output. This is a streaming flow-control API; do not assume equal or fixed
input/output counts on each call. Use matching sequences for each channel. Only the returned
output prefix is written; the remainder is untouched.

After **all** input has been consumed, call `flush(output)` repeatedly until `finished` is true.
Flush supplies zero samples beyond the right boundary and permanently closes input, even when
its output span is empty. After reset, a new stream begins at time zero and uses zero left padding.
Total output is exactly `ceil(N * outputRate / inputRate)`, as returned by `plan.outputFrames(N)`.
It is aligned to source time zero, with no extra FIR tail appended beyond the input duration.
This is suitable for duration-preserving asset conversion; it is not full-tail convolution.

Output frame zero requires `lookaheadInputFrames() + 1` input samples unless the stream ends sooner.
The reported radius is input-frame lookahead, **not** an integer plug-in latency at the output rate.
A live product must schedule/buffer delivery and account for its rate domains. Equal rates still
run the lowpass filter; route an explicit product bypass if exact sample identity is required.
Both ends can ring because padding abruptly truncates the signal. The kernel is linear phase and
can overshoot unity; there is no limiter, automatic gain normalization of content or click guarantee.

Rates are positive integers through 1e9, with output/input in [1/8,8]. They can specify Hz or a
fixed rational playback ratio. Ratios do not change during processing. A changed ratio requires
stopping borrowers and preparing/resetting another plan and stream; no continuity, pitch automation
or drift compensation is implied. M56-B2 now integrates these fixed ratios into opt-in sampler
voices; see [STREAM_SAMPLER.md](STREAM_SAMPLER.md). Runtime ratio automation remains separate work.

`restart(preparedPlan)` is an allocation-free, abrupt reset/bind operation on the processing owner.
The new plan must already be prepared and remain alive/immutable. Invalid plans leave the old
binding and state unchanged. This enables sampler voice reuse across pre-owned plans without
constructing coefficients in callbacks; it does not provide continuous or click-free transitions.

Invalid/unprepared calls, overlapping spans and spans over 65536 samples are rejected with no
state/output mutation. Plan preparation and converter binding preserve previous state on failure.
Valid spans must point to real storage. Non-finite input propagates; reset discards its history.
Finite but enormous samples may overflow; callers needing finite-only output must check it.

## Storage and processing bounds

Plan storage is `(1024 + 1) * (2 * radius + 1) * sizeof(double)`, checked before allocation against
the caller's budget (default 16 MiB). It ranges from 1,582,600 bytes for ratios >=1 to 12,603,400 bytes
at 1/8. There is no storage proportional to the numeric denominator or the audio duration.
Transactional reprepare temporarily holds both the old and candidate tables; the budget limits
the new table, not their combined peak. Other borrowers must already be stopped.
Per converter, history is exactly 2048 samples (8192 bytes for float, 16384 for double), plus fixed
pointer/counter state and padding. `tableBytes()` and `historyBytes()` exclude allocation overhead
and surrounding object state. Reset is O(1) and never reads old, unwritten history.

Each output visits a fixed number of taps (193..1537). Each call accepts/emits at most 65536 samples;
there is no allocation, file I/O, lock or waiting in processing. Double accumulation is used with
both sample types. This scalar reference path has no SIMD dispatch or real-time deadline promise.
Input duration is capped at 2^48 frames. Exact quotient/remainder timing uses bounded integer
arithmetic, so callback partitioning cannot accumulate a floating-point clock error.

## Quality evidence

The candidate passed the predeclared gates on the nine fixtures. A sampled DTFT scan evaluated 17
interpolated phases and 257 frequencies in each available pass/stop band. Its worst passband
magnitude error was 0.000016814 dB; the worst downsampling stopband was -119.276 dB. These are
sampled measurements, not mathematical bounds for every frequency/phase or every supported ratio.
An independent scan in the review of 2026-09-14, 48 phases by 4096 frequencies, agreed: passband
error at most 1.9e-5 dB, downsampling stopband at most -119.3 dB. Upsampling image rejection was
analysed there and has been gated by a test since 2026-09-23 (below).

The float streaming path separately rendered tones at 1, 10, 25, 45, 70, 85 and 90% of the lower
Nyquist. Interior output was compared with a sinusoid at the exact converted time, excluding the
filter boundaries. Across those fixtures the worst relative RMS error was about -119.37 dB.
This residual includes amplitude/phase error and imaging, rather than isolating individual images.
Out-of-band downsampling tones at 100, 103, 110, 140, 210, 310, 510 and 790% of the lower Nyquist
were tested only when below source Nyquist; the worst measured output was -125.59 dB relative to
the same sampled reference tone. No upsampling input stopband exists below source Nyquist;
`-300` in those raw table cells is an unmeasured sentinel, not 300 dB rejection.

An upsampler's stopband is on its output: a tone at a fraction f of the source Nyquist leaves
images at 2 - f, 2 + f and beyond, and the contract's 100 dB from the lower Nyquist applies to
them. Images of the passband tones above land at 1.1 and beyond and were always inside that
residual. Images of tones in the transition band land just above the Nyquist, where the kernel
rejects least, and the residual could not see them: it compares with the exact sinusoid, and a
transition-band tone comes out attenuated by an amount the contract leaves free. Since
2026-09-23 the same test (`dsp_rate_converter_quality_passband_alias_and_image_residual`) also
streams, for every fixture with a ratio above 1, tones at 92, 95, 98,
99.5 and 99.9% of the source Nyquist, fits the converted tone at its exact output frequency by
least squares on a cosine and a sine, whatever its gain and phase, and requires what the fit
leaves over the interior (every image, and anything else that is not the tone) to be at most
-100 dB relative to the unit input tone. The `max_image_residual_db` column prints it: the worst
of the five fixtures was -121.54 dB, at 48000/96000, on the MSVC and clang-cl Guarded legs alike;
the other four read -121.75 to -121.76 dB. Downsampling fixtures print the `-300` sentinel there.
No tone sits on the Nyquist itself, where a tone and its first image are one frequency. These are
sampled measurements of five tones, not a bound, and every ratio above 1 builds the same
prototype (cutoff 0.94, beta 12, radius 96), so the five fixtures differ only in the phases they
visit. The -100 dB limit belongs to this plan: a later short-kernel or voice-quality mode declares
its own image limit rather than inheriting this one.

Rates: 44100/48000 in both directions, 96000/44100 in both directions, 96000/48000 in both
directions, 7/11, 8/1 and 1/8. A separate direct sinc/Bessel reference, independent of tables and
ring indexing, checks mixed tones and a chirp with absolute tolerance 1e-6. Tests also cover
float/double equivalence, impulse centering/symmetry, DC, one-sample and empty streams, flushing,
tiny mismatched block sizes, output sentinels, rollback, overlap, non-finite recovery and 524288
frames of exact clock accounting with a near-unity ratio whose terms are near 1e9.

Disabling cutoff scaling during downsampling causes four spectral assertions to fail, including
almost unattenuated out-of-band tones. The deliberate regression was run during
development; the original candidate was restored and passes.

The image check has its own negative control, run on 2026-09-23 on the MSVC and clang-cl Guarded
legs: the cutoff for ratios at or above 1 raised from 0.94 to 0.97 of the source Nyquist,
downsampling untouched (the equal-rate kernel moves with it, which is why 48000/48000 is the fifth
of the direct-reference failures below). Both existing spectral checks still passed: the passband residual even improved
(44100/48000 read -120.63 dB against -119.37), and the dense DTFT has no upsampling stopband to
scan. The image check failed on all five upsampling fixtures at -56.16 dB. Raised to 1.06 (MSVC
only), the image check read 0.00 dB, the images at full level, and the other two still passed. The
direct reference failed on both injections too (five fixtures in `matches_direct_reference`, and
the impulse/edge test), but only because it repeats the kernel's constants, and a deliberate retune
moves it along with the plan; the image check holds the contract's clause through such a retune.
The plan was restored and all nine rate tests pass.

A processor conformance fixture shares plans across channels and exercises 2x up/down conversion
with explicit 192-frame delivery delay, automation, reset/state, layout, bypass and realtime
guards. It is a test fixture, not a replacement for the established 2x/4x oversampler.

## Installed example and reproduction

The SDK installs `examples/rate_convert` to `share/keel/examples/rate_convert`. Copy it outside the
checkout and build through `find_package(Keel)`. `keel-rate-convert input.wav new-output.wav 44100`
streams mono/stereo RIFF/WAVE input and writes a new float WAVE. It shares one plan across channels.
The example buffers its output for the existing writer with a 256 MiB sample-payload cap; its
source reader and converter histories remain bounded. The README documents its rate/format limits.
The SDK leg's `--examples` group checks 96k-to-44.1k conversion, independent stereo tones, rejection of a 30 kHz input
component, exact output duration, identical block-size replays and existing-output preservation.

Run `keel_dsp_tests --filter dsp_rate` for numerical and frequency tables. Build benchmarks with
`KEEL_BUILD_BENCHMARKS=ON`, then run `keel_dsp_bench --filter dsp_rate --json rate.json --min-seconds 0.25`
in Release. Four benchmark cases cover float/double at 44.1k-to-48k and 96k-to-44.1k. Each timed call
consumes 512 input frames, with streaming state retained; every produced output is consumed by the
benchmark. Times include this output-consumption overhead and exclude plan preparation and flush.
Record compiler/configuration, CPU and pinning; Release allocation fields are unavailable.

The [recorded research snapshot](../benchmarks/research/rate-2026-09-12/README.md) contains 72 quality
rows across MSVC/clang-cl Guarded/Release, eight Release CPU cases, the failing negative control
and exact source hashes. Median time ranged from 56.0 to 76.9 microseconds per 512 input frames
on the i9-14900HX; this is a cost measurement, not a speedup or deadline promise.

Eight DSP harness cases and one processor conformance instantiation exercise the converter; the
review of 2026-09-14 re-ran the Windows legs and the SDK leg (STATE.md records the counts). No DAW,
Mac or Linux acceptance is claimed.

Ownership and scope: [ADR-0033](adr/0033-fixed-rate-conversion.md).

## Primary references

- Julius O. Smith III, [Windowed Sinc Interpolation, Physical Audio Signal Processing](https://www.dsprelated.com/freebooks/pasp/Windowed_Sinc_Interpolation.html), accessed 2026-09-12. Bandlimited interpolation, reduced cutoff for downsampling and coefficient interpolation motivate the design. KEEL's plan, streaming contract and code are original.
- Julius O. Smith III, [Kaiser Window Beta Parameter, Spectral Audio Signal Processing](https://www.dsprelated.com/freebooks/sasp/Kaiser_Window_Beta_Parameter.html), accessed 2026-09-12. Beta trades transition width against sidelobe attenuation. Numerical performance below must come from KEEL's measurements, not the reference's examples.
