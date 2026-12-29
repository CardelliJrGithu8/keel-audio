// The DSP-unit conformance template (RS-9), continued from dsp_unit_conformance_test.cpp: the
// control-rate units (the smoothers, the ADSR envelope and its lanes), the voice lanes, white noise,
// the half-band filters, the peak window and the level detector. As there, each fixture adapts one
// unit's API, each test enables only what the unit's header documents and says why the rest is off,
// and a premise a check relies on is measured before the template runs.

#include "dsp_unit_conformance.hpp"
#include "lane_kernels.hpp"

#include <keel/dsp/envelope.hpp>
#include <keel/dsp/envelope_lanes.hpp>
#include <keel/dsp/halfband.hpp>
#include <keel/dsp/level_detector.hpp>
#include <keel/dsp/noise.hpp>
#include <keel/dsp/oscillator.hpp>
#include <keel/dsp/peak_window.hpp>
#include <keel/dsp/smoother.hpp>
#include <keel/dsp/voice_lanes.hpp>
#include <keel/simd/dispatch.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>
#include <type_traits>
#include <vector>

using namespace keel;
using conformance::DspClaims;
using conformance::DspRun;

namespace {

constexpr double kRate = 48000.0;

/// Renders a prepared fixture of type F in 64-frame calls and returns the render (the premise checks).
template <class F>
[[nodiscard]] conformance::DspRender<typename F::Sample> premiseRender(std::uint64_t frames, std::uint32_t maxFrames = 256) {
    const base::NonRealtime nrt;
    F fixture;
    if (!fixture.prepare(nrt, maxFrames).ok()) {
        return {};
    }
    const conformance::BlockPlan plan{"64", {64}};
    return conformance::renderDsp(fixture, DspRun{.maxFrames = maxFrames}, frames, plan);
}

// ---- Smoothers ------------------------------------------------------------------------------------

/// A smoother driven the way the parameter pipeline drives one: at every control tick (every kPeriod
/// frames counted from reset) the target is read from the input, set when it moved, and the smoother
/// ticks once; every frame of the period holds the value. Targets step every 1 201 frames (a quarter
/// of the steps repeat the previous value), faster than the 40 ms transition, so retargets land
/// mid-transition; at frame 5 003 the time drops to 7 ms, which applies to the transition in flight
/// (both headers). Two channels, one smoother each, stepping at different frames.
template <class Smoother, std::uint32_t kPeriod>
class SmootherFixture {
public:
    using Sample = float;
    static constexpr std::uint32_t kInputs = 2;
    static constexpr std::uint32_t kOutputs = 2;
    static constexpr bool kExponential = std::is_same_v<Smoother, dsp::ExpSmoother>;
    static constexpr const char* kName = kExponential ? (kPeriod == 1 ? "ExpSmoother (per sample)" : "ExpSmoother (period 32)")
                                                      : (kPeriod == 1 ? "LinearRamp (per sample)" : "LinearRamp (period 32)");

    base::Status prepare(const base::NonRealtime&, std::uint32_t) {
        reset();
        return {};
    }
    void reset() noexcept {
        for (Smoother& smoother : smoothers_) {
            smoother.configure(kSeconds, kRate, kPeriod);
            smoother.snap(0.0f);
        }
        frame_ = 0;
    }
    void process(const Sample* const* inputs, Sample* const* outputs, std::uint32_t frames) noexcept {
        for (std::uint32_t f = 0; f < frames; ++f, ++frame_) {
            if (frame_ == kRetimeFrame) {
                for (Smoother& smoother : smoothers_) {
                    smoother.configure(kRetimeSeconds, kRate, kPeriod);
                }
            }
            for (std::uint32_t c = 0; c < kInputs; ++c) {
                if (frame_ % kPeriod == 0) {
                    const float target = inputs[c][f];
                    if (target != smoothers_[c].target()) {
                        smoothers_[c].setTarget(target);
                    }
                    static_cast<void>(smoothers_[c].tick());
                }
                outputs[c][f] = smoothers_[c].value();
            }
        }
    }
    static Sample input(std::uint32_t channel, std::uint64_t frame) noexcept {
        const std::uint64_t step = (frame + 401u * channel) / 1201u;
        const std::uint64_t held = step % 4u == 3u ? step - 1u : step;
        return static_cast<Sample>(1.6 * conformance::conformanceNoise(channel, held * 7919u));
    }

private:
    static constexpr float kSeconds = 0.04f;
    static constexpr float kRetimeSeconds = 0.007f;
    static constexpr std::uint64_t kRetimeFrame = 5003;

    std::array<Smoother, 2> smoothers_{};
    std::uint64_t frame_ = 0;
};

// Neither smoother documents a non-finite policy ("values are expected to be finite; a NaN target
// never settles"), and neither has a buffer API to alias, so only the recovery is claimed: the
// fixture's reset is configure() and snap(), which sets value and target and leaves nothing of the
// history (smoother.hpp).
// A smoother's control is a TIME, and its whole job is to arrive at the value it was given: sweeping
// the time changes how long it takes, not how much comes out, and every point of such a sweep ends at
// the same level. A sweep that changes nothing passes by default, which is what minRiseDb exists to
// refuse - so this one says so instead of declaring a sweep that cannot fail.
const conformance::DspLiveness kSmootherLiveness = conformance::noSweep("its control is a time to arrive, not an amount: every point of such a sweep ends "
                 "at the same value, which is a sweep that cannot fail");
// A half-band stage's contract is to preserve the band it keeps and remove the one it does not:
// there is no strength to turn up, and a level that rose with it would be the defect.
const conformance::DspLiveness kTransparentLiveness = conformance::noSweep("a resampling stage has no strength: it preserves the band it keeps, so a level "
                 "that RISES with it would be the defect");
constexpr DspClaims kSmootherClaims{.resetRecoversFromNonFinite = true};

/// The premise: the outputs spend much of the render between two targets, so transitions (and the
/// retime inside one) are what the plans compare, not held values.
template <class F>
[[nodiscard]] std::uint64_t framesInTransition(std::uint64_t frames, std::uint32_t period) {
    const auto render = premiseRender<F>(frames);
    std::uint64_t moving = 0;
    for (std::uint32_t c = 0; c < F::kOutputs; ++c) {
        for (std::uint64_t f = 0; f < render.frames; ++f) {
            const float target = F::input(c, f / period * period);
            moving += render.audio[c * render.frames + f] != target ? 1u : 0u;
        }
    }
    return moving;
}

} // namespace

KEEL_TEST(conformance_dsp_smoothers_conform_per_tick_and_per_sample) {
    const DspRun run{.maxFrames = 256, .totalFrames = 8192};
    using ExpTicks = SmootherFixture<dsp::ExpSmoother, 32>;
    using ExpSamples = SmootherFixture<dsp::ExpSmoother, 1>;
    using RampTicks = SmootherFixture<dsp::LinearRamp, 32>;
    using RampSamples = SmootherFixture<dsp::LinearRamp, 1>;
    const std::uint64_t moving[] = {framesInTransition<ExpTicks>(run.totalFrames, 32), framesInTransition<ExpSamples>(run.totalFrames, 1),
                                    framesInTransition<RampTicks>(run.totalFrames, 32), framesInTransition<RampSamples>(run.totalFrames, 1)};
    std::printf("    frames between targets, of %llu per channel over two: %llu, %llu, %llu, %llu\n",
                static_cast<unsigned long long>(run.totalFrames), static_cast<unsigned long long>(moving[0]),
                static_cast<unsigned long long>(moving[1]), static_cast<unsigned long long>(moving[2]),
                static_cast<unsigned long long>(moving[3]));
    for (const std::uint64_t count : moving) {
        KEEL_CHECK(count > run.totalFrames / 2);
    }
    conformance::runDspUnitConformance<ExpTicks>(ctx, kSmootherClaims, run, kSmootherLiveness);
    conformance::runDspUnitConformance<ExpSamples>(ctx, kSmootherClaims, run, kSmootherLiveness);
    conformance::runDspUnitConformance<RampTicks>(ctx, kSmootherClaims, run, kSmootherLiveness);
    conformance::runDspUnitConformance<RampSamples>(ctx, kSmootherClaims, run, kSmootherLiveness);
}

namespace {

// ---- ADSR envelope --------------------------------------------------------------------------------

/// When one envelope of a schedule gates on and off, in frames counted from reset: on, off, on again
/// (a retrigger) and off again.
struct GateSchedule {
    std::uint64_t on;
    std::uint64_t off;
    std::uint64_t again;
    std::uint64_t offAgain;
};

/// Four schedules whose retriggers land during the attack, the decay, the sustain and the release, over
/// 44 000 frames; the times change at frames 19 200 and 35 200.
constexpr std::array<GateSchedule, 4> kGateSchedules{{{0, 12800, 320, 22400},
                                                      {160, 9600, 1920, 28800},
                                                      {256, 16000, 11200, 32000},
                                                      {96, 3200, 4800, 38400}}};
constexpr std::uint64_t kFirstRetime = 19200;  ///< a zero attack and a zero sustain
constexpr std::uint64_t kSecondRetime = 35200; ///< a slow attack and a full sustain

/// The times in force from `frame` on.
constexpr std::array<float, 4> envelopeTimes(std::uint64_t frame) noexcept {
    if (frame >= kSecondRetime) {
        return {0.5f, 0.001f, 1.0f, 2.0f};
    }
    if (frame >= kFirstRetime) {
        return {0.0f, 0.05f, 0.0f, 0.02f};
    }
    return {0.02f, 0.15f, 0.6f, 0.3f};
}

/// Whether a scheduled frame falls in the control period that starts at `tick` (a gate lands on the
/// period's tick, as a product lands note events on its control grid).
constexpr bool landsAt(std::uint64_t scheduled, std::uint64_t tick, std::uint32_t period) noexcept {
    return scheduled >= tick && scheduled - tick < period;
}

/// Four dsp::Adsr envelopes ticked once per control period (frames counted from reset) and gated by
/// kGateSchedules, the level held on every frame of its period. Observations: the four stages.
template <std::uint32_t kPeriod>
class AdsrFixture {
public:
    using Sample = float;
    static constexpr std::uint32_t kInputs = 0;
    static constexpr std::uint32_t kOutputs = 4;
    static constexpr std::uint32_t kObservations = 4;
    static constexpr const char* kName = kPeriod == 1 ? "Adsr (per sample)" : "Adsr (period 32)";

    base::Status prepare(const base::NonRealtime&, std::uint32_t) {
        for (dsp::Adsr& envelope : envelopes_) {
            envelope.configure(kRate, kPeriod);
        }
        reset();
        return {};
    }
    void reset() noexcept {
        const std::array<float, 4> times = envelopeTimes(0);
        for (dsp::Adsr& envelope : envelopes_) {
            envelope.setTimes(times[0], times[1], times[2], times[3]); // kept by Adsr::reset(): restored here
            envelope.reset();
        }
        frame_ = 0;
    }
    void process(const Sample* const*, Sample* const* outputs, std::uint32_t frames) noexcept {
        for (std::uint32_t f = 0; f < frames; ++f, ++frame_) {
            if (frame_ % kPeriod == 0) {
                if (landsAt(kFirstRetime, frame_, kPeriod) || landsAt(kSecondRetime, frame_, kPeriod)) {
                    const std::array<float, 4> times = envelopeTimes(frame_ + kPeriod - 1);
                    for (dsp::Adsr& envelope : envelopes_) {
                        envelope.setTimes(times[0], times[1], times[2], times[3]);
                    }
                }
                for (std::uint32_t e = 0; e < kOutputs; ++e) {
                    const GateSchedule& gates = kGateSchedules[e];
                    if (landsAt(gates.on, frame_, kPeriod) || landsAt(gates.again, frame_, kPeriod)) {
                        envelopes_[e].gate(true);
                    }
                    if (landsAt(gates.off, frame_, kPeriod) || landsAt(gates.offAgain, frame_, kPeriod)) {
                        envelopes_[e].gate(false);
                    }
                    static_cast<void>(envelopes_[e].tick());
                }
            }
            for (std::uint32_t e = 0; e < kOutputs; ++e) {
                outputs[e][f] = envelopes_[e].value();
            }
        }
    }
    void observe(std::span<double> values) const noexcept {
        for (std::uint32_t e = 0; e < kObservations; ++e) {
            values[e] = static_cast<double>(static_cast<int>(envelopes_[e].stage()));
        }
    }
    static Sample input(std::uint32_t, std::uint64_t) noexcept { return 0.0f; }

private:
    std::array<dsp::Adsr, 4> envelopes_{};
    std::uint64_t frame_ = 0;
};

// A generator of levels from gates and times: no input, so neither in place nor the non-finite checks
// apply.
// Same shape: an envelope's four controls are times and a sustain LEVEL, and the level is reached
// whatever the times are. What an envelope does wrong is arrive at the wrong moment, which is what
// checks 2 to 4 hold to the sample, and what dsp::AdsrLanes is held to bit for bit against dsp::Adsr.
const conformance::DspLiveness kEnvelopeLiveness = conformance::noSweep("times and a sustain level: the level arrives whatever the times are, and arriving "
                 "at the wrong moment is what checks 2 to 4 measure");
constexpr DspClaims kEnvelopeClaims{};

/// The premise: a bit per stage (Adsr::Stage order) that some observed envelope was in.
template <class F>
[[nodiscard]] unsigned stagesVisited(std::uint64_t frames) {
    const auto render = premiseRender<F>(frames);
    unsigned visited = 0;
    for (const double stage : render.observations) {
        visited |= 1u << static_cast<unsigned>(stage);
    }
    return visited;
}

} // namespace

KEEL_TEST(conformance_dsp_adsr_envelope_conforms_through_retriggers_and_live_times) {
    const DspRun run{.maxFrames = 256, .totalFrames = 44000};
    const unsigned ticks = stagesVisited<AdsrFixture<32>>(run.totalFrames);
    const unsigned samples = stagesVisited<AdsrFixture<1>>(run.totalFrames);
    std::printf("    stages visited (bits Idle, Attack, Decay, Sustain, Release): 0x%x per tick, 0x%x per sample\n", ticks,
                samples);
    KEEL_CHECK_EQ(ticks, 0x1fu);
    KEEL_CHECK_EQ(samples, 0x1fu);
    conformance::runDspUnitConformance<AdsrFixture<32>>(ctx, kEnvelopeClaims, run, kEnvelopeLiveness);
    conformance::runDspUnitConformance<AdsrFixture<1>>(ctx, kEnvelopeClaims, run, kEnvelopeLiveness);
}

namespace {

// ---- Envelope lanes -------------------------------------------------------------------------------

/// Who steps a lane set: AdsrLanes::tick per lane (the scalar edition), or the per-target kernel.
enum class LaneEdition : std::uint8_t { Scalar, Baseline, Avx2 };

[[nodiscard]] constexpr simd::Target laneTarget(LaneEdition edition) noexcept {
    return edition == LaneEdition::Avx2 ? simd::Target::Avx2 : simd::Target::Baseline;
}

/// Whether this build compiled the edition's kernels and this machine runs them.
[[nodiscard]] bool laneEditionRuns(LaneEdition edition) noexcept {
    return edition == LaneEdition::Scalar ||
           (simd::isTargetCompiled(laneTarget(edition)) && simd::isTargetSupported(laneTarget(edition)));
}

/// Lane `lane`'s gates: the retrigger lands during the attack, the decay, the release or after idle,
/// by lane modulo four; notes of different lengths start 224 frames apart.
[[nodiscard]] constexpr GateSchedule laneSchedule(std::uint64_t lane) noexcept {
    const std::uint64_t on = 32u * (3u + 7u * lane);
    const std::uint64_t off = on + 32u * (60u + 23u * lane);
    const std::uint64_t again = lane % 4u == 0u   ? on + 320u
                                : lane % 4u == 1u ? on + 32u * 45u
                                : lane % 4u == 2u ? off + 1600u
                                                  : off + 16000u;
    return {on, off, again, again + 32u * (300u + 11u * lane)};
}

/// Sixteen dsp::AdsrLanes sharing one set of times, ticked once per 32-frame control period by the
/// scalar edition or a target's kernel, gated by laneSchedule, the times changed as for AdsrFixture;
/// every frame of a period holds the levels. Observations: the sixteen stages.
template <LaneEdition kEdition>
class EnvelopeLanesFixture {
public:
    using Sample = float;
    static constexpr std::uint32_t kInputs = 0;
    static constexpr std::uint32_t kOutputs = conformance::kEnvelopeLanes;
    static constexpr std::uint32_t kObservations = conformance::kEnvelopeLanes;
    static constexpr const char* kName = kEdition == LaneEdition::Scalar     ? "AdsrLanes<16> (scalar edition)"
                                         : kEdition == LaneEdition::Baseline ? "AdsrLanes<16> (baseline kernel)"
                                                                             : "AdsrLanes<16> (avx2 kernel)";

    base::Status prepare(const base::NonRealtime&, std::uint32_t) {
        lanes_.configure(kRate, kPeriod);
        kernels_ = &conformance::laneKernels(laneTarget(kEdition));
        reset();
        return {};
    }
    void reset() noexcept {
        const std::array<float, 4> times = envelopeTimes(0);
        lanes_.setTimes(times[0], times[1], times[2], times[3]);
        for (int lane = 0; lane < conformance::kEnvelopeLanes; ++lane) {
            lanes_.reset(lane);
        }
        frame_ = 0;
    }
    void process(const Sample* const*, Sample* const* outputs, std::uint32_t frames) noexcept {
        for (std::uint32_t f = 0; f < frames; ++f, ++frame_) {
            if (frame_ % kPeriod == 0) {
                if (landsAt(kFirstRetime, frame_, kPeriod) || landsAt(kSecondRetime, frame_, kPeriod)) {
                    const std::array<float, 4> times = envelopeTimes(frame_ + kPeriod - 1);
                    lanes_.setTimes(times[0], times[1], times[2], times[3]);
                }
                for (int lane = 0; lane < conformance::kEnvelopeLanes; ++lane) {
                    const GateSchedule gates = laneSchedule(static_cast<std::uint64_t>(lane));
                    if (landsAt(gates.on, frame_, kPeriod) || landsAt(gates.again, frame_, kPeriod)) {
                        lanes_.gate(lane, true);
                    }
                    if (landsAt(gates.off, frame_, kPeriod) || landsAt(gates.offAgain, frame_, kPeriod)) {
                        lanes_.gate(lane, false);
                    }
                }
                tickLanes();
            }
            for (std::uint32_t lane = 0; lane < kOutputs; ++lane) {
                outputs[lane][f] = lanes_.value(static_cast<int>(lane));
            }
        }
    }
    void observe(std::span<double> values) const noexcept {
        for (std::uint32_t lane = 0; lane < kObservations; ++lane) {
            values[lane] = static_cast<double>(lanes_.stage[lane]);
        }
    }
    static Sample input(std::uint32_t, std::uint64_t) noexcept { return 0.0f; }

private:
    static constexpr std::uint32_t kPeriod = 32;

    void tickLanes() noexcept {
        if constexpr (kEdition == LaneEdition::Scalar) {
            for (int lane = 0; lane < conformance::kEnvelopeLanes; ++lane) {
                static_cast<void>(lanes_.tick(lane));
            }
        } else {
            kernels_->envelopeTick(lanes_, conformance::kEnvelopeLanes, levels_.data());
        }
    }

    dsp::AdsrLanes<conformance::kEnvelopeLanes> lanes_{};
    const conformance::LaneKernels* kernels_ = nullptr;
    std::array<float, conformance::kEnvelopeLanes> levels_{};
    std::uint64_t frame_ = 0;
};

} // namespace

KEEL_TEST(conformance_dsp_envelope_lanes_conform_in_the_scalar_edition_and_every_kernel) {
    using Scalar = EnvelopeLanesFixture<LaneEdition::Scalar>;
    using Baseline = EnvelopeLanesFixture<LaneEdition::Baseline>;
    using Avx2 = EnvelopeLanesFixture<LaneEdition::Avx2>;
    const DspRun run{.maxFrames = 256, .totalFrames = 44000};
    // The premises: every stage is visited, and the baseline kernel steps the lanes as the scalar
    // edition does (as the kernel header promises), so the kernel fixtures run the unit's real step.
    const auto scalar = premiseRender<Scalar>(run.totalFrames);
    unsigned visited = 0;
    for (const double stage : scalar.observations) {
        visited |= 1u << static_cast<unsigned>(stage);
    }
    const auto baseline = premiseRender<Baseline>(run.totalFrames);
    const std::size_t difference = conformance::firstDifferentBits(scalar.audio, baseline.audio);
    std::printf("    stages visited 0x%x; the baseline kernel's levels %s the scalar edition's\n", visited,
                difference == scalar.audio.size() ? "equal" : "differ from");
    KEEL_CHECK_EQ(visited, 0x1fu);
    KEEL_CHECK_EQ(difference, scalar.audio.size());
    conformance::runDspUnitConformance<Scalar>(ctx, kEnvelopeClaims, run, kEnvelopeLiveness);
    conformance::runDspUnitConformance<Baseline>(ctx, kEnvelopeClaims, run, kEnvelopeLiveness);
    if (laneEditionRuns(LaneEdition::Avx2)) {
        conformance::runDspUnitConformance<Avx2>(ctx, kEnvelopeClaims, run, kEnvelopeLiveness);
    } else {
        std::printf("    AdsrLanes<16> (avx2 kernel): not compiled in this build or not supported by this machine\n");
    }
}

namespace {

// ---- Voice lanes ----------------------------------------------------------------------------------

/// Eight voices as dsp::OscillatorLanes into dsp::SvfLanes, stepped by a target's kernel, one output
/// per lane (its low-pass). As a product does (voice_lanes.hpp), the lanes are set in scalar code at
/// control ticks, here every 64 frames counted from reset: a frequency per lane from 55 Hz to 2 kHz
/// under a slow vibrato, a cutoff and resonance per lane that sweep; the call is split there. The pulse
/// width is 0.3 and the lanes restart at phases an eighth of a turn apart.
template <dsp::Waveform kWaveform, LaneEdition kEdition>
class VoiceLanesFixture {
public:
    using Sample = float;
    static constexpr std::uint32_t kInputs = 0;
    static constexpr std::uint32_t kOutputs = conformance::kVoiceLanes;
    static constexpr const char* kName =
        kEdition == LaneEdition::Baseline
            ? (kWaveform == dsp::Waveform::Sine    ? "OscillatorLanes and SvfLanes, sine (baseline kernel)"
               : kWaveform == dsp::Waveform::Saw   ? "OscillatorLanes and SvfLanes, saw (baseline kernel)"
               : kWaveform == dsp::Waveform::Pulse ? "OscillatorLanes and SvfLanes, pulse (baseline kernel)"
                                                   : "OscillatorLanes and SvfLanes, triangle (baseline kernel)")
            : (kWaveform == dsp::Waveform::Sine    ? "OscillatorLanes and SvfLanes, sine (avx2 kernel)"
               : kWaveform == dsp::Waveform::Saw   ? "OscillatorLanes and SvfLanes, saw (avx2 kernel)"
               : kWaveform == dsp::Waveform::Pulse ? "OscillatorLanes and SvfLanes, pulse (avx2 kernel)"
                                                   : "OscillatorLanes and SvfLanes, triangle (avx2 kernel)");

    base::Status prepare(const base::NonRealtime&, std::uint32_t) {
        kernels_ = &conformance::laneKernels(laneTarget(kEdition));
        oscillator_.waveform = kWaveform;
        oscillator_.setPulseWidth(0.3f);
        reset();
        return {};
    }
    void reset() noexcept {
        for (int lane = 0; lane < conformance::kVoiceLanes; ++lane) {
            oscillator_.reset(lane, 0.125 * lane);
            filter_.reset(lane);
        }
        frame_ = 0;
    }
    void process(const Sample* const*, Sample* const* outputs, std::uint32_t frames) noexcept {
        std::uint32_t done = 0;
        while (done < frames) {
            if (frame_ % kTick == 0) {
                retune(static_cast<double>((frame_ / kTick) % 48));
            }
            const auto untilTick = static_cast<std::uint32_t>(kTick - frame_ % kTick);
            const std::uint32_t chunk = frames - done < untilTick ? frames - done : untilTick;
            std::array<float*, conformance::kVoiceLanes> lanes{};
            for (std::uint32_t lane = 0; lane < kOutputs; ++lane) {
                lanes[lane] = outputs[lane] + done;
            }
            kernels_->voiceRender[static_cast<int>(kWaveform)](oscillator_, filter_, lanes.data(), chunk);
            done += chunk;
            frame_ += chunk;
        }
    }
    static Sample input(std::uint32_t, std::uint64_t) noexcept { return 0.0f; }

private:
    static constexpr std::uint64_t kTick = 64;

    void retune(double step) noexcept {
        const double sweep = (step < 24.0 ? step : 48.0 - step) / 24.0; // a triangle over 3 072 frames
        for (int lane = 0; lane < conformance::kVoiceLanes; ++lane) {
            const double hz = 55.0 * std::exp2(0.75 * lane) * (1.0 + 0.02 * sweep);
            oscillator_.set(lane, hz, kRate);
            filter_.set(lane, 400.0 + 900.0 * lane + 1500.0 * sweep, 0.6 + 0.3 * lane, kRate);
        }
    }

    dsp::OscillatorLanes<conformance::kVoiceLanes> oscillator_{};
    dsp::SvfLanes<conformance::kVoiceLanes> filter_{};
    const conformance::LaneKernels* kernels_ = nullptr;
    std::uint64_t frame_ = 0;
};

// A generator: no input, so neither in place nor the non-finite checks apply.
const conformance::DspLiveness kVoiceLanesLiveness = conformance::noSweep("a batched voice is held to the scalar voice BIT FOR BIT on every target, which is "
                 "a stronger statement about its liveness than any band level");
constexpr DspClaims kVoiceLanesClaims{};

} // namespace

KEEL_TEST(conformance_dsp_voice_lanes_conform_for_every_waveform_and_kernel) {
    const DspRun run{.maxFrames = 256, .totalFrames = 8192};
    for (const LaneEdition edition : {LaneEdition::Baseline, LaneEdition::Avx2}) {
        if (!laneEditionRuns(edition)) {
            std::printf("    OscillatorLanes and SvfLanes (avx2 kernel): not compiled in this build or not supported by "
                        "this machine\n");
            continue;
        }
        if (edition == LaneEdition::Baseline) {
            conformance::runDspUnitConformance<VoiceLanesFixture<dsp::Waveform::Sine, LaneEdition::Baseline>>(ctx, kVoiceLanesClaims, run, kVoiceLanesLiveness);
            conformance::runDspUnitConformance<VoiceLanesFixture<dsp::Waveform::Saw, LaneEdition::Baseline>>(ctx, kVoiceLanesClaims, run, kVoiceLanesLiveness);
            conformance::runDspUnitConformance<VoiceLanesFixture<dsp::Waveform::Pulse, LaneEdition::Baseline>>(ctx, kVoiceLanesClaims, run, kVoiceLanesLiveness);
            conformance::runDspUnitConformance<VoiceLanesFixture<dsp::Waveform::Triangle, LaneEdition::Baseline>>(ctx, kVoiceLanesClaims, run, kVoiceLanesLiveness);
        } else {
            conformance::runDspUnitConformance<VoiceLanesFixture<dsp::Waveform::Sine, LaneEdition::Avx2>>(ctx, kVoiceLanesClaims, run, kVoiceLanesLiveness);
            conformance::runDspUnitConformance<VoiceLanesFixture<dsp::Waveform::Saw, LaneEdition::Avx2>>(ctx, kVoiceLanesClaims, run, kVoiceLanesLiveness);
            conformance::runDspUnitConformance<VoiceLanesFixture<dsp::Waveform::Pulse, LaneEdition::Avx2>>(ctx, kVoiceLanesClaims, run, kVoiceLanesLiveness);
            conformance::runDspUnitConformance<VoiceLanesFixture<dsp::Waveform::Triangle, LaneEdition::Avx2>>(ctx, kVoiceLanesClaims, run, kVoiceLanesLiveness);
        }
    }
}

namespace {

// ---- White noise ----------------------------------------------------------------------------------

/// Three dsp::WhiteNoise generators: two streams of one seed and a second seed, from an absolute
/// position far from zero (a negative one for the third), through process() on the first two and tick()
/// per sample on the third. At frame 3 001 counted from reset the first seeks back 2 000 frames, which
/// replays a stretch it already rendered; the call is split there.
class NoiseFixture {
public:
    using Sample = float;
    static constexpr std::uint32_t kInputs = 0;
    static constexpr std::uint32_t kOutputs = 3;
    static constexpr const char* kName = "WhiteNoise (two streams and two seeds, a seek back)";

    base::Status prepare(const base::NonRealtime&, std::uint32_t) {
        generators_[0].configure(7, 0);
        generators_[1].configure(7, 1);
        generators_[2].configure(8, 0);
        reset();
        return {};
    }
    void reset() noexcept {
        generators_[0].seek(kStart);
        generators_[1].seek(kStart);
        generators_[2].seek(-kStart);
        frame_ = 0;
    }
    void process(const Sample* const*, Sample* const* outputs, std::uint32_t frames) noexcept {
        std::uint32_t done = 0;
        while (done < frames) {
            if (frame_ == kSeekFrame) {
                generators_[0].seek(generators_[0].position() - 2000);
            }
            const std::uint32_t untilSeek = frame_ < kSeekFrame ? static_cast<std::uint32_t>(kSeekFrame - frame_) : frames;
            const std::uint32_t chunk = frames - done < untilSeek ? frames - done : untilSeek;
            generators_[0].process(outputs[0] + done, chunk);
            generators_[1].process(outputs[1] + done, chunk);
            for (std::uint32_t f = 0; f < chunk; ++f) {
                outputs[2][done + f] = generators_[2].tick();
            }
            done += chunk;
            frame_ += chunk;
        }
    }
    static Sample input(std::uint32_t, std::uint64_t) noexcept { return 0.0f; }

private:
    static constexpr std::int64_t kStart = 5000000011;
    static constexpr std::uint64_t kSeekFrame = 3001;

    std::array<dsp::WhiteNoise, 3> generators_{};
    std::uint64_t frame_ = 0;
};

// A generator: no input, so neither in place nor the non-finite checks apply. noise.hpp documents no
// reset; seek() sets the position, and the position is all the state there is.
const conformance::DspLiveness kNoiseLiveness = conformance::noSweep("a generator whose level and seed are fixed at construction: it has no control to "
                 "sweep, and its contract is a reproducible stream rather than a strength");
constexpr DspClaims kNoiseClaims{};

} // namespace

KEEL_TEST(conformance_dsp_white_noise_conforms_across_streams_seeds_and_a_seek) {
    const DspRun run{.maxFrames = 256, .totalFrames = 8192};
    // The premise: the three outputs are different noise, and the seek replays what the first output
    // rendered 2 000 frames earlier.
    const auto render = premiseRender<NoiseFixture>(run.totalFrames);
    std::uint32_t equalAcrossStreams = 0;
    std::uint32_t replayed = 0;
    for (std::uint64_t f = 0; f < render.frames; ++f) {
        equalAcrossStreams += render.audio[f] == render.audio[render.frames + f] ? 1u : 0u;
        equalAcrossStreams += render.audio[f] == render.audio[2 * render.frames + f] ? 1u : 0u;
        if (f >= 3001 && f < 5001) {
            replayed += conformance::sameBits(render.audio[f], render.audio[f - 2000]) ? 1u : 0u;
        }
    }
    std::printf("    samples equal across outputs: %u; frames replayed after the seek: %u of 2000\n", equalAcrossStreams, replayed);
    KEEL_CHECK(equalAcrossStreams < 8u);
    KEEL_CHECK_EQ(replayed, 2000u);
    conformance::runDspUnitConformance<NoiseFixture>(ctx, kNoiseClaims, run, kNoiseLiveness);
}

namespace {

// ---- Half-band filters ----------------------------------------------------------------------------

constexpr double kHalfBandBeta = 8.0;

/// The 2x interpolator on two channels. Each input frame's two output samples are a pair of output
/// channels (even, odd), so a call of n frames is the unit's call: n samples in, 2n out.
template <std::uint32_t kTaps>
class HalfBandUpsamplerFixture {
public:
    using Sample = float;
    static constexpr std::uint32_t kInputs = 2;
    static constexpr std::uint32_t kOutputs = 4;
    static constexpr const char* kName = kTaps == 31 ? "HalfBandUpsampler (31 taps)" : "HalfBandUpsampler (127 taps)";

    base::Status prepare(const base::NonRealtime& nrt, std::uint32_t maxFrames) {
        const dsp::HalfBandDesign design = dsp::HalfBandDesign::make(kTaps, kHalfBandBeta);
        upsampler_.prepare(nrt, kInputs, design);
        scratch_.assign(2 * std::size_t{maxFrames}, 0.0f);
        reset();
        return {};
    }
    void reset() noexcept { upsampler_.reset(); }
    void process(const Sample* const* inputs, Sample* const* outputs, std::uint32_t frames) noexcept {
        for (std::uint32_t c = 0; c < kInputs; ++c) {
            upsampler_.process(c, inputs[c], frames, scratch_.data());
            for (std::uint32_t f = 0; f < frames; ++f) {
                outputs[2 * c][f] = scratch_[2 * std::size_t{f}];
                outputs[2 * c + 1][f] = scratch_[2 * std::size_t{f} + 1];
            }
        }
    }
    static Sample input(std::uint32_t channel, std::uint64_t frame) noexcept {
        return static_cast<Sample>(0.9 * conformance::conformanceSignal(channel, frame, 0.11));
    }

private:
    dsp::HalfBandUpsampler upsampler_;
    std::vector<float> scratch_;
};

/// The 2x decimator on two channels. Input channels 2c and 2c + 1 are the even and the odd samples of
/// high-rate channel c, so a call of n frames is the unit's call: 2n samples in, n out.
template <std::uint32_t kTaps>
class HalfBandDownsamplerFixture {
public:
    using Sample = float;
    static constexpr std::uint32_t kInputs = 4;
    static constexpr std::uint32_t kOutputs = 2;
    static constexpr const char* kName = kTaps == 31 ? "HalfBandDownsampler (31 taps)" : "HalfBandDownsampler (127 taps)";

    base::Status prepare(const base::NonRealtime& nrt, std::uint32_t maxFrames) {
        const dsp::HalfBandDesign design = dsp::HalfBandDesign::make(kTaps, kHalfBandBeta);
        downsampler_.prepare(nrt, kOutputs, design);
        scratch_.assign(2 * std::size_t{maxFrames}, 0.0f);
        reset();
        return {};
    }
    void reset() noexcept { downsampler_.reset(); }
    void process(const Sample* const* inputs, Sample* const* outputs, std::uint32_t frames) noexcept {
        for (std::uint32_t c = 0; c < kOutputs; ++c) {
            for (std::uint32_t f = 0; f < frames; ++f) {
                scratch_[2 * std::size_t{f}] = inputs[2 * c][f];
                scratch_[2 * std::size_t{f} + 1] = inputs[2 * c + 1][f];
            }
            downsampler_.process(c, scratch_.data(), frames, outputs[c]);
        }
    }
    static Sample input(std::uint32_t channel, std::uint64_t frame) noexcept {
        // Sample 2 frame + (channel % 2) of high-rate channel channel / 2: tones near a quarter of the
        // high rate, where the decimator's transition band lies.
        return static_cast<Sample>(0.9 * conformance::conformanceSignal(channel / 2, 2 * frame + channel % 2, 0.23));
    }

private:
    dsp::HalfBandDownsampler downsampler_;
    std::vector<float> scratch_;
};

/// halfband.hpp describes FIR filters of N = 4k - 1 taps: interpolator output 2m reads the 2k inputs
/// around it and output 2m + 1 one of them, and the decimator keeps 2k even and k + 1 odd high-rate
/// samples. So a non-finite input sample reaches no output 2k frames after it (k side taps); reset()
/// is the state reset of the dsp convention (docs/DSP_DESIGN.md section 1) and zeroes the histories. No
/// policy keeps an output finite while a non-finite sample is inside the filter, and the two rates rule
/// out in place.
[[nodiscard]] constexpr DspClaims halfBandClaims(std::uint32_t sideTaps) noexcept {
    return DspClaims{.finiteAfterNonFinite = true, .nonFiniteSettleFrames = 2 * sideTaps, .resetRecoversFromNonFinite = true};
}

} // namespace

KEEL_TEST(conformance_dsp_halfband_filters_conform_up_and_down_at_two_lengths) {
    const DspRun run{.maxFrames = 256, .totalFrames = 4096};
    // The premise of the settle bound: the side taps the designs actually have.
    const std::uint32_t shortSide = dsp::HalfBandDesign::make(31, kHalfBandBeta).sideTaps;
    const std::uint32_t longSide = dsp::HalfBandDesign::make(127, kHalfBandBeta).sideTaps;
    std::printf("    side taps: %u (31 taps), %u (127 taps); non-finite settle %u and %u frames\n", shortSide, longSide,
                2 * shortSide, 2 * longSide);
    KEEL_CHECK_EQ(shortSide, 8u);
    KEEL_CHECK_EQ(longSide, 32u);
    conformance::runDspUnitConformance<HalfBandUpsamplerFixture<31>>(ctx, halfBandClaims(shortSide), run, kTransparentLiveness);
    conformance::runDspUnitConformance<HalfBandUpsamplerFixture<127>>(ctx, halfBandClaims(longSide), run, kTransparentLiveness);
    conformance::runDspUnitConformance<HalfBandDownsamplerFixture<31>>(ctx, halfBandClaims(shortSide), run, kTransparentLiveness);
    conformance::runDspUnitConformance<HalfBandDownsamplerFixture<127>>(ctx, halfBandClaims(longSide), run, kTransparentLiveness);
}

namespace {

// ---- Peak window ----------------------------------------------------------------------------------

/// Splits a run of `frames` at the scripted frames counted from reset (`frame` is the fixture's
/// counter, advanced here), calls apply(event) exactly at each and render(offset, count) for the runs
/// between; a zero-frame call renders nothing.
template <class Apply, class Render>
void splitAtFrames(std::uint64_t& frame, std::span<const std::uint64_t> events, std::uint32_t frames, Apply&& apply,
                   Render&& render) noexcept {
    std::uint32_t done = 0;
    while (done < frames) {
        std::uint32_t chunk = frames - done;
        for (std::size_t event = 0; event < events.size(); ++event) {
            if (events[event] == frame) {
                apply(event);
            } else if (events[event] > frame && events[event] - frame < chunk) {
                chunk = static_cast<std::uint32_t>(events[event] - frame);
            }
        }
        render(done, chunk);
        done += chunk;
        frame += chunk;
    }
}

constexpr std::uint32_t kPeakCapacity = 600;
constexpr std::array<std::uint64_t, 3> kLengthChanges{1500, 2700, 4100};
constexpr std::array<std::uint32_t, 3> kLengths{150, 600, 333};

/// A dsp::PeakWindow per channel (capacity 600) through process(), the length shortened to 150 at
/// frame 1 500 (the oldest entries leave at once), lengthened to 600 at 2 700 (the coverage grows back
/// tick by tick) and set to 333 at 4 100, counted from reset. The signal carries a DC offset and moves
/// its level in steps, so both extrema move. Observations: each channel's value() and covered().
template <class T, dsp::PeakWindowMode kMode>
class PeakWindowFixture {
public:
    using Sample = T;
    static constexpr std::uint32_t kInputs = 2;
    static constexpr std::uint32_t kOutputs = 2;
    static constexpr std::uint32_t kObservations = 4;
    static constexpr bool kMaximum = kMode == dsp::PeakWindowMode::Maximum;
    static constexpr const char* kName = sizeof(T) == 4 ? (kMaximum ? "PeakWindow<float> Maximum" : "PeakWindow<float> Minimum")
                                                        : (kMaximum ? "PeakWindow<double> Maximum" : "PeakWindow<double> Minimum");

    base::Status prepare(const base::NonRealtime& nrt, std::uint32_t) {
        for (dsp::PeakWindow<T>& window : windows_) {
            KEEL_TRY(window.prepare(nrt, dsp::PeakWindowConfig{kPeakCapacity, kMode}));
        }
        reset();
        return {};
    }
    void reset() noexcept {
        for (dsp::PeakWindow<T>& window : windows_) {
            window.reset();
            window.setLength(kPeakCapacity); // reset() keeps the length: the schedule's first one restored
        }
        frame_ = 0;
    }
    void process(const Sample* const* inputs, Sample* const* outputs, std::uint32_t frames) noexcept {
        splitAtFrames(
            frame_, kLengthChanges, frames,
            [&](std::size_t event) noexcept {
                for (dsp::PeakWindow<T>& window : windows_) {
                    window.setLength(kLengths[event]);
                }
            },
            [&](std::uint32_t offset, std::uint32_t count) noexcept {
                for (std::uint32_t c = 0; c < kInputs; ++c) {
                    windows_[c].process(inputs[c] + offset, outputs[c] + offset, count);
                }
            });
    }
    void observe(std::span<double> values) const noexcept {
        for (std::uint32_t c = 0; c < kInputs; ++c) {
            values[2 * c] = static_cast<double>(windows_[c].value());
            values[2 * c + 1] = static_cast<double>(windows_[c].covered());
        }
    }
    static Sample input(std::uint32_t channel, std::uint64_t frame) noexcept {
        return static_cast<Sample>(0.35 + 0.6 * conformance::conformanceSignal(channel, frame, 0.0071));
    }

private:
    std::array<dsp::PeakWindow<T>, 2> windows_{};
    std::uint64_t frame_ = 0;
};

// peak_window.hpp: input and output may be the same buffer (in place). NaN and infinities read as
// +infinity: a Maximum window reports +infinity while such a sample is inside it, and a sample stays
// inside for at most capacity() ticks, so the readings are finite 600 frames after the last one; a
// Minimum window ignores it unless every sample in the window is non-finite, and the template's burst
// never holds more non-finite samples in a row than the shortest length (measured in the test), so its
// readings stay finite throughout. reset() empties the window; the fixture restores the length.
// A sliding window over the signal it is given: its control is a LENGTH, and a longer window does
// not mean more output, it means a different statistic of the same input. The unit is checked
// against brute force elsewhere, which is exact rather than approximate.
const conformance::DspLiveness kWindowLiveness = conformance::noSweep("its control is a window LENGTH: a longer window is a different statistic of the "
                 "same input, not more of anything, and brute force already pins the values");
constexpr DspClaims kPeakMaximumClaims{
    .inPlace = true, .finiteAfterNonFinite = true, .nonFiniteSettleFrames = kPeakCapacity, .resetRecoversFromNonFinite = true};
constexpr DspClaims kPeakMinimumClaims{.inPlace = true, .finiteDuringNonFinite = true, .resetRecoversFromNonFinite = true};

} // namespace

KEEL_TEST(conformance_dsp_peak_window_conforms_in_both_modes_through_length_changes) {
    const DspRun run{.maxFrames = 256, .totalFrames = 8192};
    // The premises: the length changes take effect (coverage 150 just after the shortening, growing
    // after the lengthening, 333 at the end), and the longest run of non-finite samples the template
    // mixes into one channel is shorter than the shortest length.
    using MaxFloat = PeakWindowFixture<float, dsp::PeakWindowMode::Maximum>;
    const auto render = premiseRender<MaxFloat>(run.totalFrames);
    const auto coveredAfter = [&](std::uint64_t frames) {
        for (std::size_t i = 0; i < render.boundaries.size(); ++i) {
            if (render.boundaries[i] == frames) {
                return render.observations[i * MaxFloat::kObservations + 1];
            }
        }
        return -1.0;
    };
    const conformance::DspInput burst{0, 100, 100 + 67};
    std::uint32_t longestRun = 0;
    for (std::uint32_t c = 0; c < 2; ++c) {
        std::uint32_t streak = 0;
        for (std::uint64_t f = 0; f < 300; ++f) {
            const double sample = static_cast<double>(conformance::dspInputSample(0.5f, c, f, burst));
            streak = std::isfinite(sample) ? 0u : streak + 1u;
            longestRun = streak > longestRun ? streak : longestRun;
        }
    }
    std::printf("    coverage after 1 536, 2 752 and 8 192 frames: %.0f, %.0f, %.0f; longest non-finite run %u\n",
                coveredAfter(1536), coveredAfter(2752), coveredAfter(8192), longestRun);
    KEEL_CHECK_EQ(coveredAfter(1536), 150.0);
    KEEL_CHECK_EQ(coveredAfter(2752), 202.0);
    KEEL_CHECK_EQ(coveredAfter(8192), 333.0);
    KEEL_CHECK(longestRun < kLengths[0]);
    conformance::runDspUnitConformance<MaxFloat>(ctx, kPeakMaximumClaims, run, kWindowLiveness);
    conformance::runDspUnitConformance<PeakWindowFixture<double, dsp::PeakWindowMode::Maximum>>(ctx, kPeakMaximumClaims, run, kWindowLiveness);
    conformance::runDspUnitConformance<PeakWindowFixture<float, dsp::PeakWindowMode::Minimum>>(ctx, kPeakMinimumClaims, run, kWindowLiveness);
    conformance::runDspUnitConformance<PeakWindowFixture<double, dsp::PeakWindowMode::Minimum>>(ctx, kPeakMinimumClaims, run, kWindowLiveness);
}

namespace {

// ---- Level detector -------------------------------------------------------------------------------

constexpr std::array<std::uint64_t, 3> kDetectorChanges{1511, 4003, 6007};

/// The ballistics in force after event `event` (0 before the first): peak detection with fast attack
/// and 100 ms release; RMS over 30 ms with 10 ms attack and 300 ms release; peak detection that
/// follows rises at once and falls over 20 ms; RMS over a 1 ms window.
[[nodiscard]] constexpr dsp::LevelDetectorSettings detectorSettings(std::size_t event) noexcept {
    dsp::LevelDetectorSettings settings;
    settings.detection = dsp::LevelDetection::Peak;
    settings.attackSeconds = 0.001f;
    settings.releaseSeconds = 0.1f;
    settings.rmsSeconds = 0.03f;
    if (event >= 1) {
        settings.detection = dsp::LevelDetection::Rms;
        settings.attackSeconds = 0.01f;
        settings.releaseSeconds = 0.3f;
    }
    if (event >= 2) {
        settings.detection = dsp::LevelDetection::Peak;
        settings.attackSeconds = 0.0f;
        settings.releaseSeconds = 0.02f;
    }
    if (event >= 3) {
        settings.detection = dsp::LevelDetection::Rms;
        settings.rmsSeconds = 0.001f;
    }
    return settings;
}

/// A dsp::LevelDetector per channel at 48 kHz through tick() (the level in dB after the ballistics),
/// its settings changed at kDetectorChanges counted from reset (setSettings keeps the state), the call
/// split there. The programme is the conformance tones under decaying bursts, with a finite sample far
/// above kInputLimit at two frames. Observations: each channel's followed value and mean square.
class LevelDetectorFixture {
public:
    using Sample = float;
    static constexpr std::uint32_t kInputs = 2;
    static constexpr std::uint32_t kOutputs = 2;
    static constexpr std::uint32_t kObservations = 4;
    static constexpr const char* kName = "LevelDetector (peak and RMS, settings moved)";

    base::Status prepare(const base::NonRealtime& nrt, std::uint32_t) {
        for (dsp::LevelDetector& detector : detectors_) {
            KEEL_TRY(detector.prepare(nrt, dsp::LevelDetectorConfig{kRate}));
        }
        reset();
        return {};
    }
    void reset() noexcept {
        for (dsp::LevelDetector& detector : detectors_) {
            detector.setSettings(detectorSettings(0));
            detector.reset();
        }
        frame_ = 0;
    }
    void process(const Sample* const* inputs, Sample* const* outputs, std::uint32_t frames) noexcept {
        splitAtFrames(
            frame_, kDetectorChanges, frames,
            [&](std::size_t event) noexcept {
                for (dsp::LevelDetector& detector : detectors_) {
                    detector.setSettings(detectorSettings(event + 1));
                }
            },
            [&](std::uint32_t offset, std::uint32_t count) noexcept {
                for (std::uint32_t c = 0; c < kInputs; ++c) {
                    for (std::uint32_t f = offset; f < offset + count; ++f) {
                        outputs[c][f] = detectors_[c].tick(inputs[c][f]);
                    }
                }
            });
    }
    void observe(std::span<double> values) const noexcept {
        for (std::uint32_t c = 0; c < kInputs; ++c) {
            values[2 * c] = detectors_[c].followed();
            values[2 * c + 1] = detectors_[c].meanSquare();
        }
    }
    static Sample input(std::uint32_t channel, std::uint64_t frame) noexcept {
        if (frame == 5501u || frame == 7717u) {
            return channel == 0 ? 3.0e7f : -2.0e38f; // finite, far above the input limit
        }
        const double decay = 1.0 - static_cast<double>((frame + 400u * channel) % 1601u) / 1601.0;
        return static_cast<Sample>((0.05 + 0.95 * decay * decay * decay) * conformance::conformanceSignal(channel, frame, 0.0113));
    }

private:
    std::array<dsp::LevelDetector, 2> detectors_{};
    std::uint64_t frame_ = 0;
};

// level_detector.hpp: a non-finite sample counts as zero, so it cannot poison the recursive state and
// the level stays finite throughout; reset() clears the mean square and sets the followed value. There
// is no buffer API, so in place does not apply.
const conformance::DspLiveness kDetectorLiveness = conformance::noSweep("a detector follows its input and writes a level, not an effect: more of its "
                 "attack or release is a different shape of the same following");
constexpr DspClaims kLevelDetectorClaims{.finiteDuringNonFinite = true, .resetRecoversFromNonFinite = true};

} // namespace

KEEL_TEST(conformance_dsp_level_detector_conforms_through_settings_changes) {
    const DspRun run{.maxFrames = 256, .totalFrames = 8192};
    // The premises: the level follows the bursts over a wide range before the first over-limit sample,
    // which reads as the limit (120 dB).
    const auto render = premiseRender<LevelDetectorFixture>(run.totalFrames);
    float lowest = 1000.0f;
    float highest = -1000.0f;
    for (std::uint64_t f = 2000; f < 5501; ++f) {
        const float level = render.audio[f];
        lowest = level < lowest ? level : lowest;
        highest = level > highest ? level : highest;
    }
    const float limited = render.audio.size() > 5501 ? render.audio[5501] : 0.0f;
    std::printf("    channel 0 level over frames 2 000 to 5 500: %.2f to %.2f dB; at frame 5 501: %.2f dB\n",
                static_cast<double>(lowest), static_cast<double>(highest), static_cast<double>(limited));
    KEEL_CHECK(highest - lowest > 20.0f);
    KEEL_CHECK(limited > 100.0f);
    conformance::runDspUnitConformance<LevelDetectorFixture>(ctx, kLevelDetectorClaims, run, kDetectorLiveness);
}
