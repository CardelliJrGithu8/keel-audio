#pragma once

#include "../common/band_level.hpp"
#include "../common/block_plans.hpp"

#include <keel/base/platform.hpp>
#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/base/rt_guard.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <concepts>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <vector>

// DSP-unit conformance template (docs/REALTIME_SAFETY.md RS-7, RS-9, RS-12, RS-12b). A test adapts
// one unit's API in a fixture and calls runDspUnitConformance<Fixture>(ctx, claims, run). The
// template calls the fixture statically, through KEEL_RT helpers, so Clang's effect analysis and
// the Guarded build's RT guard both see the unit's real entry points.
//
// A fixture is a default-constructible class with:
//
//   using Sample = float;                                    // or double
//   static constexpr std::uint32_t kInputs = 2;              // 0 for a generator
//   static constexpr std::uint32_t kOutputs = 2;             // 0 for a meter
//   static constexpr const char* kName = "FdnReverb";
//   base::Status prepare(const base::NonRealtime&, std::uint32_t maxFrames);    // Control
//   void reset() noexcept;                                   // the unit's reset, and any counter the fixture keeps
//   void process(const Sample* const* inputs, Sample* const* outputs, std::uint32_t frames) noexcept;
//   static Sample input(std::uint32_t channel, std::uint64_t frame) noexcept;   // deterministic signal
//
// and optionally, for a unit whose result is a reading:
//
//   static constexpr std::uint32_t kObservations = 7;
//   void observe(std::span<double> values) const noexcept;  // writes kObservations values
//
// and, for a unit with a control that checks 7 and 8 can ride on (SweptDspFixture, MovingDspFixture):
//
//   static constexpr double kSampleRate = 48000.0;
//   void setSweptControl(double amount);                     // Control: a fresh fixture, before its render
//   void moveControl(double amount) noexcept;                // REALTIME: between two process() calls
//
// Checks (each unit claims only what its header or documentation promises; DspClaims):
//
//   1. realtime safety: process (a non-finite burst included when the unit takes input), observe and
//      reset under KEEL_CHECK_REALTIME_SAFE, and no allocation in Guarded builds;
//   2. block-partition independence: nine block plans (single frames, maximum blocks, primes, a
//      seeded random plan, zero-frame calls interleaved) give bit-identical outputs, and bit-identical
//      observations at every call boundary the plans share;
//   3. reset determinism: render, reset, render again equals a freshly prepared unit;
//   4. zero-frame calls change nothing: no output sample written, no observation changed, and the
//      render that follows equals one without them;
//   5. in place (claimed): the output buffers passed as the inputs (as many channels as both have;
//      further inputs such as a key keep their own buffers) give the separate-buffer result;
//   6. non-finite input (claimed): NaN and infinities, then finite input; the outputs (and
//      observations) are finite during the burst, or from a documented number of frames after it,
//      and reset returns the unit to a fresh one;
//   7. liveness (declared): the unit still does the thing it is for, as a relation between renders
//      rather than a property of one - see DspLiveness;
//   8. the control in motion (declared, with a sweep): the control jumps between the ends of its
//      sweep inside one render, which may not peak above every settled render by more than the unit
//      allows - see DspMotion.

namespace keel::conformance {

/// What a unit promises beyond the checks every unit runs (1 to 4).
struct DspClaims {
    /// Processing with the input buffers as the output buffers equals separate buffers.
    bool inPlace = false;
    /// Outputs are finite even while non-finite samples arrive.
    bool finiteDuringNonFinite = false;
    /// Outputs and observations are finite once `nonFiniteSettleFrames` frames have passed after
    /// the last non-finite input sample.
    bool finiteAfterNonFinite = false;
    std::uint32_t nonFiniteSettleFrames = 0;
    /// After non-finite input, reset() returns the unit to the state of a freshly prepared one.
    bool resetRecoversFromNonFinite = false;
};

/// The control in MOTION (check 8): the part of what check 7's sweep does not reach that a relation
/// between renders can see without knowing what the unit ought to output.
///
/// **The relation.** One render in which the swept control JUMPS between the two ends of the sweep,
/// `jumps` times and `jumpSpacingFrames` apart, starting from the first value; and one settled
/// render per sweep point, each as long - check 7's arrangement, lengthened. From the first jump
/// on, no window of `windowFrames` frames of the moving render may PEAK (the largest |sample| over
/// every output channel) more than `peakAllowanceDb` above the largest peak ANY settled render
/// reaches in the same window. The settled renders are the reference, so nothing has to be known
/// about what the unit should output: a unit that is right at every settled value and wrong while
/// it moves shows up as a moving render louder than every one of them.
///
/// **Against every sweep point, not the two the control jumps between**, because legitimate motion
/// passes through the values in between - a smoother spends a while in the middle of its glide - so
/// the moving render may look like any settled render at all. What it may not do is be louder than
/// all of them, and that is the shape of the defect this check exists for: a recursion whose state,
/// built under one set of coefficients, is re-read under another - a direct-form filter whose corner
/// jumps, a feedback gain applied to a state scaled for the old one - and which answers with a
/// transient that no setting of the control produces at rest.
///
/// **Jumps, in both directions, several times.** A glide moves the coefficients a little at a
/// time and gives such a state room to drain between the steps; a jump gives it none, so the
/// stimulus is a jump. And the direction decides which form fails:
/// the demonstrator in tests/conformance/dsp/dsp_liveness_test.cpp is a canonical direct form II
/// lowpass, exact at every settled corner, that blows up on UPWARD jumps and reads clean on every
/// downward one, while Keel's own Biquad - transposed direct form II - does the opposite on its
/// fixture in dsp_unit_conformance_test.cpp. Where a jump lands in the signal matters as well: the
/// demonstrator's first upward jump reads +0.0 dB and its next three read tens of dB. So one jump
/// is a coin toss; eight alternating ones put four each way at different moments of the input, and
/// every summary prints the worst window of each jump, so the log says which ones failed.
///
/// **WHAT THIS CHECK DOES NOT REACH**, said here for the same reason check 7 says it. It is a PEAK
/// relation against the loudest settled render, so it sees a moving render that is too LOUD and
/// nothing else:
///   - a recompute that drops or zeroes a sample, or a click that stays inside the envelope: a
///     missing sample is never louder than anything, and neither is a step between two values the
///     settled renders also reach - that needs a sample-step relation, which for a slow glide has
///     to take its threshold from the settled renders at the values the glide is passing;
///   - a settling slip - a unit that ends up a frame late, or never quite returns to the settled
///     render of the value it was sent to - whose peaks are right; that needs the moving render
///     compared with the settled one after the move, against a floor measured from the unit itself;
///   - a smoother that overshoots by less than the allowance: an overshoot of x per cent raises a
///     peak by at most 20 log10(1 + x/100) dB, 1.6 dB for 20 per cent, so a gain or level control
///     declares an allowance of its own far below the default;
///   - anything at the values between the two ends, which the control passes through but never
///     jumps to.
/// The first two need relations of their own, and docs/CAPABILITY_BACKLOG.md's row for a control
/// that is wrong while it moves stays open for them. So "motion: ... worst +0.0 dB" says the
/// control's jumps leave no transient louder than a settled render, and not that the journey is clean.
struct DspMotion {
    /// How many times the control jumps: to the sweep's last value, back to its first, and so on.
    std::uint32_t jumps = 8;
    /// Frames between two jumps, and before the first. DECLARED BY THE UNIT, because nothing here
    /// can know it: the processor template has a parameter's Spec to read a smoothing time from,
    /// and a unit has none - its smoothing is internal (the reverb's 80 ms) or its memory is a
    /// filter's time constant. Long enough for the control to finish ARRIVING - its smoothing, or
    /// its coefficient update - and, for a filter, for several time constants of its state, so
    /// that every jump leaves from the end it was sent to. A unit whose memory outlasts any
    /// practical render (a reverb's tail) declares the arrival time and says so beside it: its
    /// jumps then leave an unsettled tail, which a peak relation against every settled render
    /// tolerates. Zero, the default, is undeclared, and a fixture that can move its control but
    /// declares no spacing is refused rather than guessed at.
    std::uint64_t jumpSpacingFrames = 0;
    /// How far above the loudest settled render a window of the moving render may peak, in dB.
    /// **A unit derives its own, from both sides** - what its jumps legitimately read and what the
    /// defect it guards against would read - and writes both beside it, like every bound here. The
    /// default is where the units measured so far put it. Legitimate: the Svf's worst jump reads
    /// +1.0 dB on its fixture (20 Hz to 20 kHz) and +0.0 in the demonstrator, the FdnReverb's decay
    /// +0.9. Defective: the smallest FAILING jump reads +32.2 dB for Keel's Biquad and +32.7 for the
    /// demonstrator's direct form II. So 6 dB sits 5 dB above the one side and 26 below the other;
    /// that is not evidence it suits anything else, and a gain or level control needs far less.
    double peakAllowanceDb = 6.0;
    /// The window a peak is taken over, laid from each jump so that none straddles one. Short,
    /// because a window's settled reference is the loudest moment ANY settled render has in it: a
    /// long window lets a loud stretch of one settled render cover a transient elsewhere in it.
    std::uint32_t windowFrames = 256;
    /// Why this unit's control is not moved although it is swept: a control that is Control-side by
    /// contract (it reallocates, or re-derives what a realtime call may not). A swept unit whose
    /// fixture has no `moveControl` and gives no reason prints UNGATED, which is what it is.
    const char* reasonOff = nullptr;
    /// A defect this unit has measured under these jumps and recorded - check 7's `finding`, with
    /// its semantics: the moving render still runs and prints, its failures are set aside and
    /// named, `KEEL_TEST_FINDINGS=1` turns them back into failures, and **a finding the jumps no
    /// longer reproduce fails the run**. Put the conditions in the text, not just the number.
    const char* finding = nullptr;
};

/// What "this unit still does the thing it is for" means for one unit, declared so that it can be
/// measured rather than assumed (check 7).
///
/// **This template's old liveness could not fail for the reason it was written.** It asked whether
/// the reference render held a finite non-zero sample, which a unit a thousand times too quiet
/// satisfies, and so does a unit that has stopped doing its job while still passing its input
/// through. That second one is the shape that matters: EARTHQUAKE's defect was not a unit that went
/// quiet but a nonlinear loop whose character collapsed while the level stayed roughly put, which is
/// why six checks and a listening test all missed it. A split that returned its input unsplit on
/// both outputs would sail through `nonZeroOutputs > 0` too (their point, 2026-09-20).
///
/// **WHAT THIS SWEEP DOES NOT REACH, said here rather than discovered later.** Every point is a
/// freshly prepared fixture with the control set before a sample is rendered, so each is a settled
/// unit measured at rest. That catches a unit whose STEADY-STATE response stops responding, which is
/// the shape that reached a shipped product. It says nothing about a unit that is correct at every
/// settled value and wrong while the control MOVES - a coefficient update that clicks, a smoother
/// that overshoots, a recompute that drops a sample - and those are real defect classes in exactly
/// this kind of unit. A summary line reading "liveness: swept ..." must not be read as covering
/// them (EARTHQUAKE, 2026-09-20, before this landed rather than after). Check 8 (`DspMotion`,
/// 2026-09-23) now moves the control inside a render and reaches the loudest of those classes - a
/// jump that leaves a transient no settled value produces - and says in its own comment which of
/// the others it still cannot see.
///
/// So liveness here is the same relation the processor template asks
/// (tests/conformance/processor/processor_conformance.hpp, which documents the reasoning at length):
/// a control is swept, the band the unit acts in is measured at each point, and the level may not
/// FALL as the control rises, must RISE across the sweep, and - where the unit declares a number -
/// may not sit further below the unit's own INPUT than that number allows. The three differences
/// from the processor's edition are all because a unit is smaller than a model: there is no bypass
/// parameter, so the floor is measured against the input signal instead; the fixture owns the
/// control rather than a parameter id; and the sample rate comes from the fixture, because nothing
/// else here knows one.
struct DspLiveness {
    /// The band the unit acts in. Chosen with the fixture's own `input()` in front of you: a
    /// distortion's band is where its products land and not where its input already lives, and a
    /// filter's is the part of the spectrum it moves. A band that holds mostly the input is a band
    /// in which a unit that does nothing at all passes.
    double lowHz = 20.0;
    double highHz = 20000.0;
    /// The values to sweep the fixture's control through, in whatever units the fixture's
    /// `setSweptControl` takes, **ordered by increasing effect** - which for an inverse control
    /// (a Damping, a Clean, a high-pass cutoff) means the plain values descend. Fewer than two
    /// values: no sweep, and no check. The sweep must be monotonic in one direction; one that
    /// changes direction is an author error and is refused.
    ///
    /// **Put the ENDS of the control's real range on the list**, not a spread across the middle: a
    /// defect that lives in the last tenth of a knob is invisible to a sweep that stops short of it,
    /// and what such a sweep shows instead is a clean monotone rise - a pass, and a convincing one.
    std::vector<double> sweep;
    /// How far the band level may FALL between neighbouring sweep points, in dB. The check with
    /// teeth: it tests a shape - more of the control may not mean less of the effect - which is much
    /// harder to tune into passing by accident than any single threshold.
    ///
    /// **These defaults are a starting point, not a standard, and every bound here belongs to one
    /// unit.** Derive yours from both sides - what the unit's own sweep legitimately does, and what
    /// the defect you are guarding against would do - and put both in a comment beside it; a bound
    /// chosen against the working case alone can sit anywhere and happen to work. The demonstrator
    /// in tests/conformance/dsp/dsp_liveness_test.cpp separates a smallest legitimate step of
    /// +2.6 dB from a defect's -119.2 dB, so 1 dB is nowhere near either; that is what a derived
    /// bound looks like, and it is not evidence that 1 dB suits anything else. A unit with mild
    /// non-monotonic ripple across its sweep will trip it legitimately, and the answer then is that
    /// unit's own two numbers - NOT loosening a shared default until everything passes, which is
    /// choosing a sweep that agrees, one level up (EARTHQUAKE, 2026-09-20). The same unit here reads
    /// a 10.7 dB spread at its fundamental and 47.8 dB in the band above, on the same sweep: if the
    /// band alone moves the spread by a factor of four, no single threshold can be right for
    /// everything.
    double maxFallDb = 1.0;
    /// How far the level must RISE from the bottom of the sweep to the top, in dB. A sweep that
    /// changes nothing tests nothing, and it does so by PASSING. Set it to 0 only with a comment
    /// saying why this control's effect is invisible to a band level.
    double minRiseDb = 0.5;
    /// How far below the unit's own INPUT, in the same band, the output may sit with the control at
    /// the TOP of its sweep. This is the analogue of the processor template's bypass comparison: a
    /// unit has no bypass parameter, but the signal it was given is what "not having it" sounds
    /// like. NaN, the default, means the unit has not declared one and the check does not run - a
    /// limiter, a gate, a filter's stop band and a distortion measured in a band its input does not
    /// occupy all legitimately sit below their input, so a number here is a claim about this unit
    /// and not a framework constant. A generator (kInputs == 0) has no input to be compared with and
    /// reports the floor as not applicable rather than passing on nothing.
    double belowInputDb = std::numeric_limits<double>::quiet_NaN();
    /// How long the swept renders are, when that is not `DspRun::totalFrames`. Zero, the default,
    /// uses the run's. It moves the measuring window LATER rather than making it longer (the window
    /// is the last 4096 frames at most - `bandWindowFrames`), which is what a unit whose character
    /// arrives slowly needs, and it leaves checks 1 to 6 rendering at the run's own length.
    std::uint64_t totalFrames = 0;
    /// Why this unit declares no sweep, when it declares none: a converter, a meter, a delay line
    /// with no amount of its own. A unit that gives neither a sweep nor a reason is reported as
    /// UNGATED in the summary, which is the honest description of it - no check ran, so no check
    /// passed. This is NOT the field for a unit that has the control, has measured it, and has found
    /// the claim does not hold today: that is `finding`.
    const char* reasonOff = nullptr;
    /// A defect this unit has measured and recorded, which its own sweep currently fails on. The
    /// sweep still runs and still prints every level; its failures are set aside and named rather
    /// than reddening the gate, and `KEEL_TEST_FINDINGS=1` turns them back into real failures.
    /// **A finding that stops failing fails the run**, because a set-aside that cannot notice its own
    /// repair is the thing this check exists against; the message says the DECLARED SWEEP no longer
    /// reproduces it, which for a sharp-edged defect is much weaker than "fixed". Put the conditions
    /// in the text and not only the number: a level is not a number, it is a number and its
    /// conditions.
    const char* finding = nullptr;
    /// Check 8: the same control moved inside one render - see DspMotion. It runs only where there
    /// is a sweep to move along, so a unit with no sweep prints nothing for it. The `{}` is not
    /// decoration: without a default member initializer, clang-cl reads every designated
    /// initializer that leaves this field out as missing it, which is an error on two legs.
    DspMotion motion{};
};

/// "This unit declares no sweep, and here is why" - the common case, as one call rather than an
/// aggregate with a single field set. Clang refuses a designated initializer that skips fields
/// (-Wmissing-designated-field-initializers, an error here), so `{.reasonOff = "..."}` does not
/// compile on one of the four legs even though MSVC takes it; this also reads better than the form
/// that does.
[[nodiscard]] inline DspLiveness noSweep(const char* why) {
    DspLiveness declared;
    declared.reasonOff = why;
    return declared;
}

/// How much is rendered.
struct DspRun {
    std::uint32_t maxFrames = 256;   ///< the unit is prepared for this; no call is larger
    std::uint64_t totalFrames = 4096; ///< frames per render
    std::uint64_t seed = 0x5EEDu;    ///< the random block plans
};

inline constexpr std::uint32_t kMaxDspChannels = 16;
inline constexpr std::uint32_t kMaxDspObservations = 16;

template <class F>
concept DspFixture = requires(F& fixture, const base::NonRealtime& nrt, const typename F::Sample* const* inputs,
                              typename F::Sample* const* outputs, std::uint32_t frames) {
    typename F::Sample;
    { F::kInputs } -> std::convertible_to<std::uint32_t>;
    { F::kOutputs } -> std::convertible_to<std::uint32_t>;
    { F::kName } -> std::convertible_to<const char*>;
    { fixture.prepare(nrt, frames) } -> std::same_as<base::Status>;
    { fixture.reset() } noexcept;
    { fixture.process(inputs, outputs, frames) } noexcept;
    { F::input(std::uint32_t{}, std::uint64_t{}) } noexcept -> std::convertible_to<typename F::Sample>;
};

template <class F>
concept ObservingDspFixture = DspFixture<F> && requires(const F& fixture, std::span<double> values) {
    { F::kObservations } -> std::convertible_to<std::uint32_t>;
    { fixture.observe(values) } noexcept;
};

/// A fixture whose unit has a control that liveness can ride on (check 7). `setSweptControl` is a
/// CONTROL-side call, made on a freshly prepared fixture before its render and never during one, so
/// it may do whatever prepare() may do - recompute a table, re-derive coefficients. The sample rate
/// is the fixture's because the fixture is what configured the unit with one; a band in Hz declared
/// against a different rate than the unit runs at is a measurement of nothing.
template <class F>
concept SweptDspFixture = DspFixture<F> && requires(F& fixture, double amount) {
    { F::kSampleRate } -> std::convertible_to<double>;
    fixture.setSweptControl(amount);
};

/// A swept fixture whose control can also MOVE while the unit renders (check 8). `moveControl` is a
/// REALTIME call, made between two process() calls on a fixture that is part-way through a render:
/// it takes the same values as `setSweptControl` and does to the unit what a product's automation
/// would - store a setting the unit ramps to, or re-design coefficients between two samples - and
/// nothing a realtime call may not do, which check 8 verifies by running the moving render under
/// the realtime guard. `setSweptControl` may reset the unit, since it only ever meets a fresh one;
/// this must not, because the state the control finds when it moves is the point.
template <class F>
concept MovingDspFixture = SweptDspFixture<F> && requires(F& fixture, double amount) {
    { fixture.moveControl(amount) } noexcept;
};

template <class F>
[[nodiscard]] constexpr std::uint32_t dspObservationCount() noexcept {
    if constexpr (ObservingDspFixture<F>) {
        return F::kObservations;
    } else {
        return 0;
    }
}

// The realtime entry points: annotated, so Clang verifies every call the fixture makes into the unit.

template <class F>
void dspProcess(F& fixture, const typename F::Sample* const* inputs, typename F::Sample* const* outputs,
                std::uint32_t frames) noexcept KEEL_RT {
    fixture.process(inputs, outputs, frames);
}

template <class F>
void dspReset(F& fixture) noexcept KEEL_RT {
    fixture.reset();
}

template <class F>
void dspMoveControl(F& fixture, double amount) noexcept KEEL_RT {
    fixture.moveControl(amount);
}

template <class F>
void dspObserve(const F& fixture, std::span<double> values) noexcept KEEL_RT {
    if constexpr (ObservingDspFixture<F>) {
        fixture.observe(values);
    } else {
        static_cast<void>(fixture);
        static_cast<void>(values);
    }
}

/// Where a render reads its input: the fixture's signal at `frame + offset`, with a fixed pattern of
/// NaN, +infinity and -infinity mixed into the rendered frames [burstBegin, burstEnd).
struct DspInput {
    std::uint64_t offset = 0;
    std::uint64_t burstBegin = 0;
    std::uint64_t burstEnd = 0;
};

template <class Sample>
[[nodiscard]] Sample dspInputSample(Sample signal, std::uint32_t channel, std::uint64_t rendered,
                                    const DspInput& input) noexcept {
    if (rendered < input.burstBegin || rendered >= input.burstEnd) {
        return signal;
    }
    switch ((rendered - input.burstBegin + 3u * channel) % 6u) {
    case 0:
        return std::numeric_limits<Sample>::quiet_NaN();
    case 1:
        return std::numeric_limits<Sample>::infinity();
    case 3:
        return -std::numeric_limits<Sample>::infinity();
    case 5:
        return -std::numeric_limits<Sample>::quiet_NaN();
    default:
        return signal;
    }
}

/// One render: the outputs channel after channel, and the observations taken before the first call
/// and after every call that rendered frames, with the frame count at which each was taken.
template <class Sample>
struct DspRender {
    std::uint64_t frames = 0;
    std::vector<Sample> audio;
    std::vector<double> observations;
    std::vector<std::uint64_t> boundaries;
    std::uint32_t zeroFrameCalls = 0;
    std::uint32_t zeroFrameWrites = 0;       ///< zero-frame calls after which an output sample had changed
    std::uint32_t zeroFrameObservations = 0; ///< zero-frame calls after which an observation had changed
};

/// Renders `frames` frames through a prepared fixture, cycling the plan's call sizes (clamped to
/// the frames left and to run.maxFrames). In place, input channel c below min(kInputs, kOutputs) is
/// written into output buffer c and that buffer is passed as both; further input channels (an
/// external key, say) keep buffers of their own.
template <DspFixture F>
[[nodiscard]] DspRender<typename F::Sample> renderDsp(F& fixture, const DspRun& run, std::uint64_t frames,
                                                      const BlockPlan& plan, bool inPlace = false,
                                                      const DspInput& input = {}) {
    using Sample = typename F::Sample;
    const std::uint32_t inputs = F::kInputs;
    const std::uint32_t outputs = F::kOutputs;
    const std::uint32_t observed = dspObservationCount<F>();
    const std::size_t block = run.maxFrames;
    constexpr Sample kSentinel = static_cast<Sample>(-1234.5);
    DspRender<Sample> result;
    result.frames = frames;
    result.audio.assign(std::size_t{outputs} * frames, Sample{0});
    std::vector<Sample> inStore(std::size_t{inputs} * block);
    std::vector<Sample> outStore(std::size_t{outputs} * block);
    std::array<const Sample*, kMaxDspChannels> inPointers{};
    std::array<Sample*, kMaxDspChannels> outPointers{};
    for (std::uint32_t c = 0; c < outputs; ++c) {
        outPointers[c] = outStore.data() + c * block;
    }
    const std::uint32_t shared = inPlace ? (inputs < outputs ? inputs : outputs) : 0;
    for (std::uint32_t c = 0; c < inputs; ++c) {
        inPointers[c] = c < shared ? outPointers[c] : inStore.data() + c * block;
    }
    std::array<double, kMaxDspObservations> values{};
    std::array<double, kMaxDspObservations> earlier{};
    const auto record = [&](std::uint64_t boundary) {
        dspObserve(fixture, std::span<double>(values.data(), observed));
        result.boundaries.push_back(boundary);
        result.observations.insert(result.observations.end(), values.begin(), values.begin() + observed);
    };
    if constexpr (dspObservationCount<F>() > 0) {
        record(0);
    }
    std::vector<Sample> snapshot;
    std::uint64_t cursor = 0;
    std::size_t index = 0;
    while (cursor < frames && !plan.sizes.empty()) {
        std::uint64_t size = plan.sizes[index++ % plan.sizes.size()];
        size = size < frames - cursor ? size : frames - cursor;
        size = size < block ? size : block;
        const auto count = static_cast<std::uint32_t>(size);
        for (std::uint32_t c = 0; c < inputs; ++c) {
            Sample* destination = c < shared ? outPointers[c] : inStore.data() + c * block;
            for (std::uint32_t f = 0; f < count; ++f) {
                const Sample signal = F::input(c, cursor + f + input.offset);
                destination[f] = dspInputSample(signal, c, cursor + f, input);
            }
        }
        if (count == 0) {
            ++result.zeroFrameCalls;
            for (std::uint32_t c = shared; c < outputs; ++c) { // a shared buffer holds its input instead
                std::fill(outPointers[c], outPointers[c] + block, kSentinel);
            }
            snapshot = outStore;
            dspObserve(fixture, std::span<double>(earlier.data(), observed));
        }
        dspProcess(fixture, inPointers.data(), outPointers.data(), count);
        if (count == 0) {
            result.zeroFrameWrites += firstDifferentBits(snapshot, outStore) != outStore.size() ? 1u : 0u;
            dspObserve(fixture, std::span<double>(values.data(), observed));
            bool changed = false;
            for (std::uint32_t o = 0; o < observed; ++o) {
                changed = changed || !sameBits(values[o], earlier[o]);
            }
            result.zeroFrameObservations += changed ? 1u : 0u;
            continue;
        }
        for (std::uint32_t c = 0; c < outputs; ++c) {
            for (std::uint32_t f = 0; f < count; ++f) {
                result.audio[c * frames + cursor + f] = outPointers[c][f];
            }
        }
        cursor += count;
        if constexpr (dspObservationCount<F>() > 0) {
            record(cursor);
        }
    }
    return result;
}

template <class Sample>
[[nodiscard]] std::string dspSampleText(Sample value) {
    if constexpr (sizeof(Sample) == 4) {
        return std::format("{} (0x{:08x})", value, std::bit_cast<std::uint32_t>(value));
    } else {
        return std::format("{} (0x{:016x})", value, std::bit_cast<std::uint64_t>(value));
    }
}

/// Compares `other` with `reference`: the outputs bit for bit, and each observation of `other` with
/// the reference's at the same frame count. A reference with an observation after every frame (a
/// single-frame render) serves any plan; otherwise both renders must share their call boundaries.
/// Returns an empty string when they agree, else the first difference.
template <class Sample>
[[nodiscard]] std::string compareDspRenders(const DspRender<Sample>& reference, const DspRender<Sample>& other,
                                            std::uint32_t observed) {
    if (reference.frames != other.frames || reference.audio.size() != other.audio.size()) {
        return std::format("render lengths differ: {} and {} frames", reference.frames, other.frames);
    }
    const std::size_t sample = firstDifferentBits(reference.audio, other.audio);
    if (sample != reference.audio.size()) {
        const std::uint64_t frames = reference.frames == 0 ? 1 : reference.frames;
        return std::format("output channel {} frame {}: {} against {}", sample / frames, sample % frames,
                           dspSampleText(other.audio[sample]), dspSampleText(reference.audio[sample]));
    }
    if (observed == 0) {
        return {};
    }
    const bool everyFrame = reference.boundaries.size() == reference.frames + 1;
    if (!everyFrame && reference.boundaries != other.boundaries) {
        return "the renders do not share their call boundaries";
    }
    for (std::size_t i = 0; i < other.boundaries.size(); ++i) {
        const std::uint64_t boundary = other.boundaries[i];
        const std::size_t at = everyFrame ? static_cast<std::size_t>(boundary) : i;
        for (std::uint32_t o = 0; o < observed; ++o) {
            const double mine = other.observations[i * observed + o];
            const double theirs = reference.observations[at * observed + o];
            if (!sameBits(mine, theirs)) {
                return std::format("observation {} after {} frames: {} (0x{:016x}) against {} (0x{:016x})", o,
                                   boundary, mine, std::bit_cast<std::uint64_t>(mine), theirs,
                                   std::bit_cast<std::uint64_t>(theirs));
            }
        }
    }
    return {};
}

/// What the reference render held, so a summary can show the checks were not vacuous.
struct DspEvidence {
    std::size_t plans = 0;
    std::size_t outputSamples = 0;
    std::size_t nonZeroOutputs = 0;          ///< finite, non-zero samples of the single-frame render
    std::uint32_t finiteObservationsAtEnd = 0;
    std::uint32_t movedObservations = 0;     ///< observations whose end value differs from the first
    std::string liveness;                    ///< check 7's sweep and levels, its reason, or UNGATED
    std::string motion;                      ///< check 8's jumps and excesses, its reason, or UNGATED;
                                             ///< empty for a unit with no sweep to move along
};

/// A freshly prepared fixture, or null when prepare failed.
template <DspFixture F>
[[nodiscard]] std::unique_ptr<F> prepareDsp(const base::NonRealtime& nrt, const DspRun& run) {
    auto fixture = std::make_unique<F>();
    if (!fixture->prepare(nrt, run.maxFrames).ok()) {
        return nullptr;
    }
    return fixture;
}

template <class F>
void reportDspDifference(keel::testing::Context& ctx, const char* check, const BlockPlan& plan,
                         const std::string& difference, const char* file, int line) {
    if (difference.empty()) {
        ctx.pass();
    } else {
        ctx.fail(std::format("{}: {}, block plan '{}' {}: {}", F::kName, check, plan.name, describeSizes(plan.sizes),
                             difference),
                 file, line);
    }
}

/// 1. process (with a non-finite burst when the unit takes input), observe and reset under the
/// guard; no allocation in Guarded builds.
template <DspFixture F>
void checkDspRealtimeSafety(keel::testing::Context& ctx, const base::NonRealtime& nrt, const DspRun& run) {
    using Sample = typename F::Sample;
    const std::unique_ptr<F> fixture = prepareDsp<F>(nrt, run);
    KEEL_REQUIRE(fixture != nullptr);
    const std::uint32_t block = run.maxFrames;
    const std::uint32_t half = block / 2 + 1 < block ? block / 2 + 1 : block;
    const std::vector<std::uint32_t> sizes{block, 1, 0, half, block, 0, 7 < block ? 7u : block, block};
    constexpr std::size_t kBurstCall = 3;
    constexpr std::size_t kResetAfterCall = 4;
    DspInput input{};
    std::uint64_t position = 0;
    std::vector<Sample> inStore(sizes.size() * F::kInputs * std::size_t{block});
    for (std::size_t call = 0; call < sizes.size(); ++call) {
        if (call == kBurstCall) {
            input.burstBegin = position;
            input.burstEnd = position + sizes[call];
        }
        for (std::uint32_t c = 0; c < F::kInputs; ++c) {
            for (std::uint32_t f = 0; f < sizes[call]; ++f) {
                const Sample signal = F::input(c, position + f);
                inStore[(call * F::kInputs + c) * block + f] = dspInputSample(signal, c, position + f, input);
            }
        }
        position += sizes[call];
    }
    std::vector<Sample> outStore(std::size_t{F::kOutputs} * block);
    const std::uint32_t observed = dspObservationCount<F>();
    std::array<double, kMaxDspObservations> values{};
    F& unit = *fixture;
    std::uint64_t allocations = 0;
    const auto probe = [&]() noexcept {
        const std::uint64_t allocationsBefore = base::guard::allocationCount();
        std::array<const Sample*, kMaxDspChannels> in{};
        std::array<Sample*, kMaxDspChannels> out{};
        for (std::uint32_t c = 0; c < F::kOutputs; ++c) {
            out[c] = outStore.data() + c * std::size_t{block};
        }
        for (std::size_t call = 0; call < sizes.size(); ++call) {
            for (std::uint32_t c = 0; c < F::kInputs; ++c) {
                in[c] = inStore.data() + (call * F::kInputs + c) * block;
            }
            dspProcess(unit, in.data(), out.data(), sizes[call]);
            dspObserve(unit, std::span<double>(values.data(), observed));
            if (call == kResetAfterCall) {
                dspReset(unit);
            }
        }
        allocations = base::guard::allocationCount() - allocationsBefore;
    };
    KEEL_CHECK_REALTIME_SAFE(F::kName, probe);
    KEEL_CHECK_EQ(allocations, std::uint64_t{0}); // always 0 outside Guarded builds
}

/// 2. Every standard block plan renders bit-identically to single frames.
template <DspFixture F>
void checkDspPartitionIndependence(keel::testing::Context& ctx, const base::NonRealtime& nrt, const DspRun& run,
                                   DspEvidence& evidence) {
    const std::vector<BlockPlan> plans = standardBlockPlans(run.maxFrames, run.seed);
    const std::unique_ptr<F> first = prepareDsp<F>(nrt, run);
    KEEL_REQUIRE(first != nullptr);
    const auto reference = renderDsp(*first, run, run.totalFrames, plans[0]);
    // A render that is silent, or readings that never move, would make every comparison vacuous.
    const std::uint32_t observed = dspObservationCount<F>();
    evidence.plans = plans.size();
    evidence.outputSamples = reference.audio.size();
    for (const auto sample : reference.audio) {
        evidence.nonZeroOutputs += std::isfinite(static_cast<double>(sample)) && sample != 0 ? 1u : 0u;
    }
    const std::size_t last = reference.boundaries.empty() ? 0 : reference.boundaries.size() - 1;
    for (std::uint32_t o = 0; o < observed; ++o) {
        const double end = reference.observations[last * observed + o];
        evidence.finiteObservationsAtEnd += std::isfinite(end) ? 1u : 0u;
        evidence.movedObservations += sameBits(end, reference.observations[o]) ? 0u : 1u;
    }
    if constexpr (F::kOutputs > 0) {
        KEEL_CHECK(evidence.nonZeroOutputs > 0);
    }
    if constexpr (dspObservationCount<F>() > 0) {
        KEEL_CHECK(evidence.movedObservations > 0);
    }
    for (std::size_t p = 1; p < plans.size(); ++p) {
        const std::unique_ptr<F> fixture = prepareDsp<F>(nrt, run);
        KEEL_REQUIRE(fixture != nullptr);
        const auto other = renderDsp(*fixture, run, run.totalFrames, plans[p]);
        reportDspDifference<F>(ctx, "block-partition independence", plans[p],
                               compareDspRenders(reference, other, dspObservationCount<F>()), __FILE__, __LINE__);
        KEEL_CHECK_EQ(other.zeroFrameWrites, 0u);
        KEEL_CHECK_EQ(other.zeroFrameObservations, 0u);
    }
}

/// 3. A unit dirtied with another signal and reset renders what a freshly prepared unit renders.
template <DspFixture F>
void checkDspResetDeterminism(keel::testing::Context& ctx, const base::NonRealtime& nrt, const DspRun& run) {
    const std::vector<BlockPlan> plans = standardBlockPlans(run.maxFrames, run.seed);
    const BlockPlan& plan = plans[7];
    const std::unique_ptr<F> fresh = prepareDsp<F>(nrt, run);
    const std::unique_ptr<F> reused = prepareDsp<F>(nrt, run);
    KEEL_REQUIRE(fresh != nullptr && reused != nullptr);
    const auto reference = renderDsp(*fresh, run, run.totalFrames, plan);
    const DspInput elsewhere{104729u, 0, 0};
    static_cast<void>(renderDsp(*reused, run, run.totalFrames / 2 + 13, plans[3], false, elsewhere));
    dspReset(*reused);
    const auto again = renderDsp(*reused, run, run.totalFrames, plan);
    reportDspDifference<F>(ctx, "reset determinism", plan, compareDspRenders(reference, again, dspObservationCount<F>()),
                           __FILE__, __LINE__);
}

/// 4. Zero-frame calls before and between blocks write no output, change no observation and leave
/// the render equal to one without them.
template <DspFixture F>
void checkDspZeroFrames(keel::testing::Context& ctx, const base::NonRealtime& nrt, const DspRun& run) {
    const std::vector<BlockPlan> plans = standardBlockPlans(run.maxFrames, run.seed);
    BlockPlan zeros{"64 zero-frame calls before every maximum block", std::vector<base::Frames>(64, 0)};
    zeros.sizes.push_back(run.maxFrames);
    const std::unique_ptr<F> plain = prepareDsp<F>(nrt, run);
    const std::unique_ptr<F> interrupted = prepareDsp<F>(nrt, run);
    KEEL_REQUIRE(plain != nullptr && interrupted != nullptr);
    const auto reference = renderDsp(*plain, run, run.totalFrames, plans[1]);
    const auto other = renderDsp(*interrupted, run, run.totalFrames, zeros);
    reportDspDifference<F>(ctx, "zero-frame calls", zeros, compareDspRenders(reference, other, dspObservationCount<F>()),
                           __FILE__, __LINE__);
    KEEL_CHECK(other.zeroFrameCalls >= 64u);
    KEEL_CHECK_EQ(other.zeroFrameWrites, 0u);
    KEEL_CHECK_EQ(other.zeroFrameObservations, 0u);
}

/// 5. The output buffers passed as the inputs give the separate-buffer result (claimed units only).
template <DspFixture F>
void checkDspInPlace(keel::testing::Context& ctx, const base::NonRealtime& nrt, const DspRun& run) {
    KEEL_REQUIRE(F::kInputs > 0 && F::kOutputs > 0);
    const std::vector<BlockPlan> plans = standardBlockPlans(run.maxFrames, run.seed);
    for (const std::size_t p : {std::size_t{3}, std::size_t{7}}) {
        const std::unique_ptr<F> separate = prepareDsp<F>(nrt, run);
        const std::unique_ptr<F> shared = prepareDsp<F>(nrt, run);
        KEEL_REQUIRE(separate != nullptr && shared != nullptr);
        const auto reference = renderDsp(*separate, run, run.totalFrames, plans[p]);
        const auto other = renderDsp(*shared, run, run.totalFrames, plans[p], true);
        reportDspDifference<F>(ctx, "in place", plans[p],
                               compareDspRenders(reference, other, dspObservationCount<F>()), __FILE__, __LINE__);
    }
}

/// 6. Non-finite input (claimed units only), under one block plan: finite signal, a burst mixing
/// NaN, +infinity and -infinity into every input channel, then finite signal again.
template <DspFixture F>
void checkDspNonFiniteUnder(keel::testing::Context& ctx, const base::NonRealtime& nrt, const DspClaims& claims,
                            const DspRun& run, const BlockPlan& plan) {
    KEEL_REQUIRE(F::kInputs > 0);
    constexpr std::uint64_t kBurstFrames = 67;
    const std::uint64_t lead = run.totalFrames / 4 + 1;
    const std::uint64_t clean = lead + kBurstFrames + claims.nonFiniteSettleFrames;
    const std::uint64_t total = clean + run.totalFrames / 2;
    const DspInput input{0, lead, lead + kBurstFrames};
    const std::unique_ptr<F> poisoned = prepareDsp<F>(nrt, run);
    KEEL_REQUIRE(poisoned != nullptr);
    const auto render = renderDsp(*poisoned, run, total, plan, false, input);
    const auto describe = [&](const char* what, std::uint64_t at, double value) {
        return std::format("{}: block plan '{}': {} {} is {}; non-finite input over frames [{}, {}), settle {} frames",
                           F::kName, plan.name, what, at, value, lead, lead + kBurstFrames,
                           claims.nonFiniteSettleFrames);
    };
    if (claims.finiteDuringNonFinite || claims.finiteAfterNonFinite) {
        const std::uint64_t from = claims.finiteDuringNonFinite ? 0 : clean;
        bool finite = true;
        for (std::uint32_t c = 0; c < F::kOutputs && finite; ++c) {
            for (std::uint64_t f = from; f < total; ++f) {
                const double value = static_cast<double>(render.audio[c * total + f]);
                if (!std::isfinite(value)) {
                    KEEL_FAIL(describe(std::format("output channel {} frame", c).c_str(), f, value));
                    finite = false;
                    break;
                }
            }
        }
        const std::uint32_t observed = dspObservationCount<F>();
        for (std::size_t i = 0; i < render.boundaries.size() && finite; ++i) {
            for (std::uint32_t o = 0; o < observed && render.boundaries[i] >= clean; ++o) {
                if (!std::isfinite(render.observations[i * observed + o])) {
                    KEEL_FAIL(describe(std::format("observation {} after frames", o).c_str(), render.boundaries[i],
                                       render.observations[i * observed + o]));
                    finite = false;
                    break;
                }
            }
        }
        if (finite) {
            ctx.pass();
        }
    }
    if (claims.resetRecoversFromNonFinite) {
        dspReset(*poisoned);
        const auto again = renderDsp(*poisoned, run, run.totalFrames, plan);
        const std::unique_ptr<F> fresh = prepareDsp<F>(nrt, run);
        KEEL_REQUIRE(fresh != nullptr);
        const auto reference = renderDsp(*fresh, run, run.totalFrames, plan);
        reportDspDifference<F>(ctx, "reset after non-finite input", plan,
                               compareDspRenders(reference, again, dspObservationCount<F>()), __FILE__, __LINE__);
    }
}

/// 6. Under single frames (every sample starts a call) and the seeded random plan.
template <DspFixture F>
void checkDspNonFinite(keel::testing::Context& ctx, const base::NonRealtime& nrt, const DspClaims& claims,
                       const DspRun& run) {
    const std::vector<BlockPlan> plans = standardBlockPlans(run.maxFrames, run.seed);
    checkDspNonFiniteUnder<F>(ctx, nrt, claims, run, plans[0]);
    checkDspNonFiniteUnder<F>(ctx, nrt, claims, run, plans[7]);
}

/// The band level of a render: the MEAN over its output channels, in power.
///
/// The mean rather than the sum the processor template takes of a bus, because here one of the
/// levels compared is the unit's own input, which need not have the same number of channels - a sum
/// would read a stereo-to-mono unit 3 dB below its input for arithmetic reasons rather than audible
/// ones. Within one sweep the two agree up to a constant, so the fall and rise checks cannot tell
/// them apart; the floor can.
template <class Sample>
[[nodiscard]] double dspBandLevelDb(std::span<const Sample> audio, std::uint64_t frames, std::uint32_t channels,
                                    double sampleRate, const DspLiveness& liveness) {
    if (channels == 0 || frames == 0 || audio.size() < std::size_t{channels} * frames) {
        return kSilentDb;
    }
    std::vector<float> channel(static_cast<std::size_t>(frames));
    double power = 0.0;
    for (std::uint32_t c = 0; c < channels; ++c) {
        for (std::size_t f = 0; f < channel.size(); ++f) {
            // A float measure on purpose: a double unit's extra precision lives far below anything
            // this check is about, and one measure for both sample types keeps the two comparable.
            channel[f] = static_cast<float>(audio[std::size_t{c} * frames + f]);
        }
        const double db = bandLevelDb(channel, sampleRate, liveness.lowHz, liveness.highHz);
        power += db <= kSilentDb ? 0.0 : std::pow(10.0, db / 10.0);
    }
    power /= static_cast<double>(channels);
    return power > 0.0 ? 10.0 * std::log10(power) : kSilentDb;
}

/// The same measure taken of the signal the fixture feeds itself - what this unit was given, which
/// is the nearest thing a unit has to "not having it".
template <DspFixture F>
[[nodiscard]] double dspInputBandLevelDb(std::uint64_t frames, double sampleRate, const DspLiveness& liveness) {
    using Sample = typename F::Sample;
    if constexpr (F::kInputs == 0) {
        return kSilentDb;
    } else {
        std::vector<Sample> audio(std::size_t{F::kInputs} * frames);
        for (std::uint32_t c = 0; c < F::kInputs; ++c) {
            for (std::uint64_t f = 0; f < frames; ++f) {
                audio[std::size_t{c} * frames + f] = F::input(c, f);
            }
        }
        return dspBandLevelDb<Sample>(audio, frames, F::kInputs, sampleRate, liveness);
    }
}

/// Every swept value with the level it produced, because a verdict is something to believe and a row
/// of numbers is something to look at - and which of them are equal is what tells a flat sweep's
/// causes apart.
[[nodiscard]] inline std::string dspSweepText(const DspLiveness& declared, const std::vector<double>& levels) {
    std::string text;
    for (std::size_t i = 0; i < levels.size() && i < declared.sweep.size(); ++i) {
        text += std::format("{}{} -> {:.1f} dB", i == 0 ? "" : ", ", declared.sweep[i], levels[i]);
    }
    return text;
}

/// Whether the environment asks for findings to be real failures (docs/TESTING.md).
[[nodiscard]] inline bool dspFindingsAreFailures() {
    const char* value = std::getenv("KEEL_TEST_FINDINGS");
    return value != nullptr && value[0] == '1';
}

/// 7. Liveness: the unit still does the thing it is for, as a relation between renders.
///
/// Each swept render is a freshly prepared fixture with the control set before a sample is rendered,
/// so what differs between two renders is the control and nothing else. Block plan: maximum blocks,
/// since check 2 has already established that every plan renders the same samples.
template <DspFixture F>
void checkDspLiveness(keel::testing::Context& ctx, const base::NonRealtime& nrt, const DspRun& run,
                      const DspLiveness& declared, DspEvidence& evidence) {
    if (declared.sweep.size() < 2) {
        // No check runs, so none is recorded as passing. What the summary says depends only on
        // whether the unit gave a reason.
        evidence.liveness = declared.reasonOff != nullptr
                                ? std::format("no sweep, declared: {}", declared.reasonOff)
                                : std::string("UNGATED: this unit declares no liveness sweep and no reason for none");
        return;
    }
    if constexpr (!SweptDspFixture<F>) {
        KEEL_FAIL(std::format("{}: liveness: a sweep of {} values is declared, but this fixture is not a "
                              "SweptDspFixture - it needs `static constexpr double kSampleRate` and "
                              "`void setSweptControl(double)`. A declaration the fixture cannot carry out is not a "
                              "check that passes; it is a check that never ran.",
                              F::kName, declared.sweep.size()));
        evidence.liveness = "declared a sweep the fixture cannot carry out";
        return;
    } else {
        // A sweep that turns round means nothing in either reading, so it is refused before it runs.
        const bool up = declared.sweep.back() > declared.sweep.front();
        for (std::size_t i = 1; i < declared.sweep.size(); ++i) {
            if (up ? !(declared.sweep[i] > declared.sweep[i - 1]) : !(declared.sweep[i] < declared.sweep[i - 1])) {
                KEEL_FAIL(std::format("{}: liveness: the sweep changes direction in plain value at {} -> {}: order it "
                                      "by increasing EFFECT, which for an inverse control (a Damping, a Clean, a Dry, "
                                      "a high-pass cutoff) means largest value first",
                                      F::kName, declared.sweep[i - 1], declared.sweep[i]));
                evidence.liveness = "the declared sweep changes direction";
                return;
            }
        }
        const std::uint64_t frames = declared.totalFrames > 0 ? declared.totalFrames : run.totalFrames;
        const std::vector<BlockPlan> plans = standardBlockPlans(run.maxFrames, run.seed);
        const BlockPlan& plan = plans[1];
        // Every verdict is collected rather than reported as it happens, because what is done with a
        // failure depends on whether the unit has declared a finding: a red gate, a set-aside that
        // prints, or - when a finding is declared and nothing fails - a failure of its own.
        std::vector<std::string> failures;
        std::size_t comparisons = 0;
        const auto verdict = [&](bool ok, std::string message) {
            ++comparisons;
            if (!ok) {
                failures.push_back(std::move(message));
            }
        };
        std::vector<double> levels;
        for (const double amount : declared.sweep) {
            const std::unique_ptr<F> fixture = prepareDsp<F>(nrt, run);
            KEEL_REQUIRE(fixture != nullptr);
            fixture->setSweptControl(amount);
            const DspRender<typename F::Sample> render = renderDsp(*fixture, run, frames, plan);
            levels.push_back(dspBandLevelDb<typename F::Sample>(render.audio, frames, F::kOutputs, F::kSampleRate,
                                                                declared));
            if (levels.size() > 1) {
                const double fall = levels[levels.size() - 2] - levels.back();
                verdict(fall <= declared.maxFallDb,
                        std::format("{}: liveness: the level in {:.0f}-{:.0f} Hz FELL {:.1f} dB as the control went "
                                    "from {} to {} ({:.1f} dB to {:.1f} dB), past the {:.1f} dB this unit allows: "
                                    "more of the effect is producing less of it.",
                                    F::kName, declared.lowHz, declared.highHz, fall, declared.sweep[levels.size() - 2],
                                    declared.sweep[levels.size() - 1], levels[levels.size() - 2], levels.back(),
                                    declared.maxFallDb));
            }
        }
        const std::size_t window = bandWindowFrames(static_cast<std::size_t>(frames));
        const double windowStartMs = 1000.0 * static_cast<double>(frames - window) / F::kSampleRate;
        const double windowEndMs = 1000.0 * static_cast<double>(frames) / F::kSampleRate;
        const double rise = levels.back() - levels.front();
        verdict(rise >= declared.minRiseDb,
                std::format("{}: liveness: the control went from {} to {} and the level in {:.0f}-{:.0f} Hz, measured "
                            "over the last {} frames ({:.0f} to {:.0f} ms), changed by only {:.1f} dB - under the "
                            "{:.1f} dB this unit declares. Three things cause it. (1) The band may hold the part this "
                            "control does not move, so declare the band where the added content lands. (2) The window "
                            "may close before the character arrives - give `liveness.totalFrames` a length of its "
                            "own. (3) Or this is not the control the effect's strength rides on.",
                            F::kName, declared.sweep.front(), declared.sweep.back(), declared.lowHz, declared.highHz,
                            window, windowStartMs, windowEndMs, rise, declared.minRiseDb));
        std::string summary =
            std::format("swept a control over {} values in {:.0f}-{:.0f} Hz across the last {} frames ({:.0f} to "
                        "{:.0f} ms): {}",
                        declared.sweep.size(), declared.lowHz, declared.highHz, window, windowStartMs, windowEndMs,
                        dspSweepText(declared, levels));
        if (std::isnan(declared.belowInputDb)) {
            summary += ", no floor against the input declared";
        } else if constexpr (F::kInputs == 0) {
            // A generator has nothing it was given, and "louder than nothing" is the check this
            // template already had and that could not fail. Say so rather than pass on it.
            summary += ", floor against the input NOT APPLICABLE (a generator has no input)";
        } else {
            const double inputDb = dspInputBandLevelDb<F>(frames, F::kSampleRate, declared);
            if (inputDb <= kSilentDb) {
                summary += ", floor against the input NOT APPLICABLE (the input is silent in the band)";
            } else {
                const double engaged = levels.back();
                verdict(engaged >= inputDb - declared.belowInputDb,
                        std::format("{}: liveness: with the control at {} - the top of its sweep - the level in "
                                    "{:.0f}-{:.0f} Hz is {:.1f} dB, which is {:.1f} dB BELOW the unit's own input "
                                    "({:.1f} dB) and past the {:.1f} dB this unit allows: the effect fully engaged is "
                                    "quieter than not having it.",
                                    F::kName, declared.sweep.back(), declared.lowHz, declared.highHz, engaged,
                                    inputDb - engaged, inputDb, declared.belowInputDb));
                summary += std::format(", input {:.1f} dB, floor {:.1f} dB", inputDb, declared.belowInputDb);
            }
        }
        // What the verdicts mean depends on whether this unit has declared a finding. The levels are
        // appended here rather than inside each message, because a message built inside the loop can
        // only name the levels measured so far.
        const std::string tail = std::format(" The sweep: {}", dspSweepText(declared, levels));
        const auto failAll = [&]() {
            for (const std::string& failure : failures) {
                ctx.fail(failure + tail, __FILE__, __LINE__);
            }
        };
        const auto passRest = [&]() {
            for (std::size_t i = failures.size(); i < comparisons; ++i) {
                ctx.pass();
            }
        };
        if (declared.finding == nullptr) {
            failAll();
            passRest();
            evidence.liveness = summary;
            return;
        }
        if (failures.empty()) {
            KEEL_FAIL(std::format("{}: liveness: the declared sweep NO LONGER REPRODUCES the finding '{}' - every "
                                  "check passes. That is not the same as the defect being fixed: a sharp-edged one "
                                  "moves rather than going away, so confirm it against the conditions the finding "
                                  "names before you believe it, and then delete the finding so the gate is real "
                                  "again. The sweep: {}",
                                  F::kName, declared.finding, dspSweepText(declared, levels)));
            evidence.liveness =
                summary + std::format(", finding '{}' NO LONGER REPRODUCED by this sweep", declared.finding);
            return;
        }
        if (dspFindingsAreFailures()) {
            failAll();
            passRest();
            evidence.liveness =
                summary + std::format(", finding '{}', failing because KEEL_TEST_FINDINGS=1", declared.finding);
            return;
        }
        // Nothing is recorded as passing and nothing reddens: the unit has looked, and says so.
        evidence.liveness = summary + std::format(", {} of {} checks FAIL, set aside on finding '{}' "
                                                  "(KEEL_TEST_FINDINGS=1 to fail on it); first: {}",
                                                  failures.size(), comparisons, declared.finding, failures.front());
    }
}

/// The frames [begin, end) of one window check 8 compares, and the jump it follows (from 1).
struct DspMotionWindow {
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
    std::uint32_t jump = 0;
};

/// Check 8's windows: laid from each jump up to the next, the last up to the end of the render, so
/// that none straddles a jump and every one belongs to exactly one.
[[nodiscard]] inline std::vector<DspMotionWindow> dspMotionWindows(const DspMotion& motion) {
    std::vector<DspMotionWindow> windows;
    for (std::uint32_t jump = 1; jump <= motion.jumps; ++jump) {
        const std::uint64_t begin = std::uint64_t{jump} * motion.jumpSpacingFrames;
        const std::uint64_t end = begin + motion.jumpSpacingFrames;
        for (std::uint64_t at = begin; at < end; at += motion.windowFrames) {
            windows.push_back(DspMotionWindow{at, std::min<std::uint64_t>(at + motion.windowFrames, end), jump});
        }
    }
    return windows;
}

/// The largest |sample| over every output channel, in each window. A non-finite sample makes its
/// window's peak infinite, so a render that has blown up cannot read as a quiet one.
template <class Sample>
[[nodiscard]] std::vector<double> dspWindowPeaks(const std::vector<Sample>& audio, std::uint64_t frames,
                                                 std::uint32_t channels, const std::vector<DspMotionWindow>& windows) {
    std::vector<double> peaks(windows.size(), 0.0);
    for (std::size_t w = 0; w < windows.size(); ++w) {
        for (std::uint32_t c = 0; c < channels; ++c) {
            for (std::uint64_t f = windows[w].begin; f < windows[w].end; ++f) {
                const double magnitude = std::fabs(static_cast<double>(audio[c * frames + f]));
                peaks[w] = std::isfinite(magnitude) ? std::max(peaks[w], magnitude)
                                                    : std::numeric_limits<double>::infinity();
            }
        }
    }
    return peaks;
}

/// How far the moving render's peak sits above the settled one, in dB: 0 for two silent windows,
/// +infinity for sound where every settled render is silent.
[[nodiscard]] inline double dspPeakExcessDb(double moving, double settled) noexcept {
    if (moving == settled) {
        return 0.0;
    }
    if (settled == 0.0) {
        return std::numeric_limits<double>::infinity();
    }
    return 20.0 * std::log10(moving / settled);
}

/// Check 8's moving render: a prepared fixture, set to the sweep's first value by the caller, moved
/// to `moves[k]` through moveControl at frame (k + 1) x `spacing` - between two process() calls,
/// the block split there - and rendered in maximum blocks otherwise. Check 2 has already shown
/// that where the blocks split changes no sample, so the split is not a difference between this
/// render and the settled ones. The input is laid out BEFORE the render and the render itself runs
/// under the realtime guard, because moveControl is a realtime entry point and nothing else checks
/// it. Returns the outputs channel after channel, as DspRender holds them.
template <class F>
[[nodiscard]] std::vector<typename F::Sample> renderMovingDsp(keel::testing::Context& ctx, F& fixture,
                                                              const DspRun& run, std::uint64_t frames,
                                                              std::uint64_t spacing, const std::vector<double>& moves) {
    using Sample = typename F::Sample;
    const std::uint64_t block = run.maxFrames == 0 ? 1 : run.maxFrames;
    std::vector<Sample> inputs(std::size_t{F::kInputs} * frames);
    for (std::uint32_t c = 0; c < F::kInputs; ++c) {
        for (std::uint64_t f = 0; f < frames; ++f) {
            inputs[c * frames + f] = F::input(c, f);
        }
    }
    std::vector<Sample> audio(std::size_t{F::kOutputs} * frames, Sample{0});
    const auto render = [&]() noexcept {
        std::array<const Sample*, kMaxDspChannels> in{};
        std::array<Sample*, kMaxDspChannels> out{};
        std::uint64_t cursor = 0;
        std::size_t next = 0; // the next move to make
        while (cursor < frames) {
            if (next < moves.size() && cursor == (next + 1) * spacing) {
                dspMoveControl(fixture, moves[next]);
                ++next;
            }
            std::uint64_t size = frames - cursor < block ? frames - cursor : block;
            if (next < moves.size() && (next + 1) * spacing - cursor < size) {
                size = (next + 1) * spacing - cursor;
            }
            for (std::uint32_t c = 0; c < F::kInputs; ++c) {
                in[c] = inputs.data() + c * frames + cursor;
            }
            for (std::uint32_t c = 0; c < F::kOutputs; ++c) {
                out[c] = audio.data() + c * frames + cursor;
            }
            dspProcess(fixture, in.data(), out.data(), static_cast<std::uint32_t>(size));
            cursor += size;
        }
    };
    const std::string what = std::format("{}: motion, the moving render", F::kName);
    KEEL_CHECK_REALTIME_SAFE(what.c_str(), render);
    return audio;
}

/// 8. The control in motion: it jumps between the ends of the sweep inside one render, and no
/// window of that render may peak above every settled render by more than the unit allows (see
/// DspMotion for the relation, why it is shaped this way, and what it does not reach).
///
/// The settled renders are check 7's - a freshly prepared fixture, the control set before a sample
/// is rendered, maximum blocks - made as long as the moving one. The verdict is one per JUMP, taken
/// at the worst window between it and the next, so a unit that fails in one direction only reads
/// as half its jumps failing and the per-jump row in the summary says which half.
template <DspFixture F>
void checkDspMotion(keel::testing::Context& ctx, const base::NonRealtime& nrt, const DspRun& run,
                    const DspLiveness& declared, DspEvidence& evidence) {
    const DspMotion& motion = declared.motion;
    if (declared.sweep.size() < 2) {
        return; // nothing to move along, and check 7 has already said why
    }
    if constexpr (!SweptDspFixture<F>) {
        return; // check 7 has already failed on the sweep this fixture cannot carry out
    } else if constexpr (!MovingDspFixture<F>) {
        // No check runs, so none is recorded as passing - the same honesty as check 7's UNGATED.
        evidence.motion = motion.reasonOff != nullptr
                              ? std::format("not moved, declared: {}", motion.reasonOff)
                              : std::string("UNGATED: the control is swept but never moved - the fixture has no "
                                            "`moveControl` and gives no motion.reasonOff");
        return;
    } else {
        if (motion.reasonOff != nullptr) {
            evidence.motion = std::format("not moved, declared: {}", motion.reasonOff);
            return;
        }
        if (motion.jumps == 0 || motion.jumpSpacingFrames == 0 || motion.windowFrames == 0) {
            KEEL_FAIL(std::format("{}: motion: this fixture can move its control, but the declaration has {} jumps "
                                  "{} frames apart in windows of {} frames. Declare jumpSpacingFrames from the unit - "
                                  "at least its own smoothing time and several of its time constants - because "
                                  "nothing here can know how long it takes to arrive. A declaration that cannot run "
                                  "is not a check that passed.",
                                  F::kName, motion.jumps, motion.jumpSpacingFrames, motion.windowFrames));
            evidence.motion = "declared jumps that cannot run";
            return;
        }
        if constexpr (F::kOutputs == 0) {
            // A meter has no peak to compare, and "0 against 0" would read 0 dB and pass.
            evidence.motion = "NOT APPLICABLE: a unit with no outputs has no peak to compare";
            return;
        }
        // Check 7 refuses a sweep that changes direction and has already failed on it; its ends are
        // then not the ends of the range, and jumping between them would print a line that looks
        // meaningful and is not.
        const bool up = declared.sweep.back() > declared.sweep.front();
        for (std::size_t i = 1; i < declared.sweep.size(); ++i) {
            if (up ? !(declared.sweep[i] > declared.sweep[i - 1]) : !(declared.sweep[i] < declared.sweep[i - 1])) {
                evidence.motion = "not run: the declared sweep changes direction (check 7 has failed on it)";
                return;
            }
        }
        using Sample = typename F::Sample;
        const std::uint64_t spacing = motion.jumpSpacingFrames;
        const std::uint64_t frames = (std::uint64_t{motion.jumps} + 1) * spacing;
        const std::vector<DspMotionWindow> windows = dspMotionWindows(motion);
        const std::vector<BlockPlan> plans = standardBlockPlans(run.maxFrames, run.seed);
        const double first = declared.sweep.front();
        const double last = declared.sweep.back();
        const auto target = [&](std::uint32_t jump) { return jump % 2 == 1 ? last : first; };
        const auto origin = [&](std::uint32_t jump) { return jump % 2 == 1 ? first : last; };

        // The reference: in every window, the largest peak any settled render reaches, and whose.
        std::vector<double> settled(windows.size(), 0.0);
        std::vector<std::size_t> loudest(windows.size(), 0);
        std::vector<Sample> atFirst; // the settled render the moving one starts from, for the guard below
        for (std::size_t point = 0; point < declared.sweep.size(); ++point) {
            const std::unique_ptr<F> fixture = prepareDsp<F>(nrt, run);
            KEEL_REQUIRE(fixture != nullptr);
            fixture->setSweptControl(declared.sweep[point]);
            const DspRender<Sample> render = renderDsp(*fixture, run, frames, plans[1]);
            if (point == 0) {
                atFirst = render.audio;
            }
            const std::vector<double> peaks = dspWindowPeaks(render.audio, frames, F::kOutputs, windows);
            for (std::size_t w = 0; w < windows.size(); ++w) {
                if (!std::isfinite(peaks[w])) {
                    // A reference that has blown up is no reference, and a moving render compared
                    // with it would pass on nothing.
                    KEEL_FAIL(std::format("{}: motion: the SETTLED render at {} is not finite over frames [{}, {}), "
                                          "so there is nothing to compare the moving render with",
                                          F::kName, declared.sweep[point], windows[w].begin, windows[w].end));
                    evidence.motion = "a settled render is not finite";
                    return;
                }
                if (point == 0 || peaks[w] > settled[w]) {
                    settled[w] = peaks[w];
                    loudest[w] = point;
                }
            }
        }

        std::vector<double> moves;
        for (std::uint32_t jump = 1; jump <= motion.jumps; ++jump) {
            moves.push_back(target(jump));
        }
        const std::unique_ptr<F> moving = prepareDsp<F>(nrt, run);
        KEEL_REQUIRE(moving != nullptr);
        moving->setSweptControl(first);
        const std::vector<Sample> audio = renderMovingDsp(ctx, *moving, run, frames, spacing, moves);
        const std::vector<double> peaks = dspWindowPeaks(audio, frames, F::kOutputs, windows);

        // IT MUST HAVE MOVED. A moveControl that does nothing - or stores a value the unit only
        // applies on reset or setSweptControl - renders exactly the settled render it started from,
        // every window of which is by construction within the reference, so all eight jumps would
        // pass and the line would read as a clean unit. That is check 7's "a sweep that changes
        // nothing tests nothing, and it does so by PASSING" in another form (the batch review of
        // 2026-09-23: with the fixtures' moveControl disabled, the Svf corner and the reverb stayed
        // green). So the moving render must differ from that settled render somewhere after the
        // first jump, or no jump is recorded as passing.
        bool moved = false;
        for (std::uint32_t c = 0; c < F::kOutputs && !moved; ++c) {
            for (std::uint64_t f = spacing; f < frames; ++f) {
                const std::size_t at = static_cast<std::size_t>(std::uint64_t{c} * frames + f);
                if (!sameBits(audio[at], atFirst[at])) {
                    moved = true;
                    break;
                }
            }
        }
        if (!moved) {
            KEEL_FAIL(std::format("{}: motion: the control never moved - from the first jump on, the moving render is "
                                  "bit for bit the settled render at {}. moveControl must change what the unit does "
                                  "from the next sample, on the realtime path; a value kept for the next reset or "
                                  "setSweptControl is not a move, and jumps that did not happen cannot pass.",
                                  F::kName, first));
            evidence.motion = std::format("the control never moved: the moving render is the settled render at {}",
                                          first);
            return;
        }

        // The worst window of each jump, and of the whole render.
        std::vector<double> worst(motion.jumps, -std::numeric_limits<double>::infinity());
        std::vector<std::size_t> worstWindow(motion.jumps, 0);
        std::size_t overall = 0;
        std::vector<double> excess(windows.size());
        for (std::size_t w = 0; w < windows.size(); ++w) {
            excess[w] = dspPeakExcessDb(peaks[w], settled[w]);
            const std::size_t jump = windows[w].jump - 1;
            const bool opens = w == 0 || windows[w - 1].jump != windows[w].jump;
            if (opens || excess[w] > worst[jump]) {
                worst[jump] = excess[w];
                worstWindow[jump] = w;
            }
            if (excess[w] > excess[overall]) {
                overall = w;
            }
        }
        std::string perJump;
        for (std::size_t jump = 0; jump < worst.size(); ++jump) {
            perJump += std::format("{}{:+.1f}", jump == 0 ? "" : ", ", worst[jump]);
        }
        const auto where = [&](std::size_t w) {
            return std::format("over frames [{}, {}) after jump {} ({} -> {}): moving peak {:.4g} against {:.4g}, "
                               "the loudest settled render there (at {})",
                               windows[w].begin, windows[w].end, windows[w].jump, origin(windows[w].jump),
                               target(windows[w].jump), peaks[w], settled[w], declared.sweep[loudest[w]]);
        };

        // Collected rather than reported as they happen, for check 7's reason: what is done with a
        // failure depends on whether the unit has declared a finding.
        std::vector<std::string> failures;
        for (std::uint32_t jump = 1; jump <= motion.jumps; ++jump) {
            const std::size_t w = worstWindow[jump - 1];
            if (!(worst[jump - 1] <= motion.peakAllowanceDb)) {
                failures.push_back(std::format(
                    "{}: motion: jump {} of {} peaks {:+.1f} dB above every settled render {}, past the {:.1f} dB "
                    "this unit allows: it is louder while its control moves than at any value the control can "
                    "rest at.",
                    F::kName, jump, motion.jumps, worst[jump - 1], where(w), motion.peakAllowanceDb));
            }
        }
        const std::size_t comparisons = motion.jumps;
        const double spacingMs = 1000.0 * static_cast<double>(spacing) / F::kSampleRate;
        const std::string summary =
            std::format("{} jumps between {} and {} every {} frames ({:.0f} ms), windows of {} frames; worst window "
                        "per jump {} dB; worst {:+.1f} dB {}; allowance {:.1f} dB",
                        motion.jumps, first, last, spacing, spacingMs, motion.windowFrames, perJump, excess[overall],
                        where(overall), motion.peakAllowanceDb);
        const std::string tail = std::format(" Worst window per jump: {} dB.", perJump);
        const auto failAll = [&]() {
            for (const std::string& failure : failures) {
                ctx.fail(failure + tail, __FILE__, __LINE__);
            }
        };
        const auto passRest = [&]() {
            for (std::size_t i = failures.size(); i < comparisons; ++i) {
                ctx.pass();
            }
        };
        if (motion.finding == nullptr) {
            failAll();
            passRest();
            evidence.motion = summary;
            return;
        }
        if (failures.empty()) {
            KEEL_FAIL(std::format("{}: motion: the declared jumps NO LONGER REPRODUCE the finding '{}' - every jump "
                                  "passes. That is not the same as the defect being fixed: confirm it against the "
                                  "conditions the finding names before you believe it, and then delete the finding so "
                                  "the gate is real again. Worst window per jump: {} dB.",
                                  F::kName, motion.finding, perJump));
            evidence.motion =
                summary + std::format(", finding '{}' NO LONGER REPRODUCED by these jumps", motion.finding);
            return;
        }
        if (dspFindingsAreFailures()) {
            failAll();
            passRest();
            evidence.motion =
                summary + std::format(", finding '{}', failing because KEEL_TEST_FINDINGS=1", motion.finding);
            return;
        }
        evidence.motion = summary + std::format(", {} of {} jumps FAIL, set aside on finding '{}' "
                                                "(KEEL_TEST_FINDINGS=1 to fail on it); first: {}",
                                                failures.size(), comparisons, motion.finding, failures.front());
    }
}

/// Runs every check the unit claims. Prints one line naming the checks that ran.
template <DspFixture F>
void runDspUnitConformance(keel::testing::Context& ctx, const DspClaims& claims = {}, const DspRun& run = {},
                           const DspLiveness& liveness = {}) {
    const base::NonRealtime nrt;
    const bool nonFinite = claims.finiteDuringNonFinite || claims.finiteAfterNonFinite || claims.resetRecoversFromNonFinite;
    DspEvidence evidence;
    checkDspRealtimeSafety<F>(ctx, nrt, run);
    checkDspPartitionIndependence<F>(ctx, nrt, run, evidence);
    checkDspResetDeterminism<F>(ctx, nrt, run);
    checkDspZeroFrames<F>(ctx, nrt, run);
    if (claims.inPlace) {
        checkDspInPlace<F>(ctx, nrt, run);
    }
    if (nonFinite) {
        checkDspNonFinite<F>(ctx, nrt, claims, run);
    }
    checkDspLiveness<F>(ctx, nrt, run, liveness, evidence);
    checkDspMotion<F>(ctx, nrt, run, liveness, evidence);
    std::string held;
    if constexpr (F::kOutputs > 0) {
        held += std::format("{} of {} output samples non-zero", evidence.nonZeroOutputs, evidence.outputSamples);
    }
    if constexpr (dspObservationCount<F>() > 0) {
        held += std::format("{}{} of {} observations finite at the end, {} moved", held.empty() ? "" : "; ",
                            evidence.finiteObservationsAtEnd, dspObservationCount<F>(), evidence.movedObservations);
    }
    // Check 8's line only where there was a sweep to move along: a unit with none has nothing to say.
    const std::string motion = evidence.motion.empty() ? std::string{} : "      motion: " + evidence.motion + "\n";
    std::printf("    %s: realtime, %zu block plans over %llu frames (%s), reset, zero-frame calls%s%s%s%s\n"
                "      liveness: %s\n%s",
                F::kName, evidence.plans, static_cast<unsigned long long>(run.totalFrames), held.c_str(),
                claims.inPlace ? ", in place" : "", claims.finiteDuringNonFinite ? ", finite during non-finite input" : "",
                claims.finiteAfterNonFinite ? ", finite after non-finite input" : "",
                claims.resetRecoversFromNonFinite ? ", reset recovers from non-finite input" : "",
                evidence.liveness.c_str(), motion.c_str());
}

} // namespace keel::conformance
