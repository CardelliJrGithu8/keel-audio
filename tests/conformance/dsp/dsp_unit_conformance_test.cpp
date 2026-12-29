// The DSP-unit conformance template (RS-9) instantiated for a representative set of keel/dsp units.
// Each fixture adapts one unit's API; each test enables only the checks the unit's header or
// documentation promises, and says why the others are off.

#include "dsp_unit_conformance.hpp"

#include <keel/dsp/adaa_clipper.hpp>
#include <keel/dsp/adaa_waveshaper.hpp>
#include <keel/dsp/cubic_curve.hpp>
#include <keel/dsp/delay_line.hpp>
#include <keel/dsp/fdn_reverb.hpp>
#include <keel/dsp/filters.hpp>
#include <keel/dsp/halfband.hpp>
#include <keel/dsp/interpolation.hpp>
#include <keel/dsp/linked_compressor.hpp>
#include <keel/dsp/lookahead_limiter.hpp>
#include <keel/dsp/loudness.hpp>
#include <keel/dsp/oscillator.hpp>
#include <keel/dsp/piecewise_curve.hpp>
#include <keel/dsp/rate_conversion_plan.hpp>
#include <keel/dsp/rate_converter.hpp>
#include <keel/dsp/true_peak.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <span>
#include <type_traits>
#include <utility>

using namespace keel;
using conformance::DspClaims;
using conformance::DspRun;

namespace {

// ---- ADAA clipper ---------------------------------------------------------------------------------

/// Two independent channel histories through the unit's buffer API, driven three times past the
/// clipping joins, with the sample type's extremes now and then.
template <class T, dsp::ClipCurve kCurve>
class ClipperFixture {
public:
    using Sample = T;
    static constexpr std::uint32_t kInputs = 2;
    static constexpr std::uint32_t kOutputs = 2;
    static constexpr const char* kName = sizeof(T) == 4 ? (kCurve == dsp::ClipCurve::Hard ? "AdaaClipper<float> hard"
                                                                                           : "AdaaClipper<float> soft cubic")
                                                        : (kCurve == dsp::ClipCurve::Hard ? "AdaaClipper<double> hard"
                                                                                           : "AdaaClipper<double> soft cubic");

    base::Status prepare(const base::NonRealtime&, std::uint32_t) {
        reset();
        return {};
    }
    void reset() noexcept {
        for (auto& unit : units_) {
            unit.reset();
        }
    }
    void process(const Sample* const* inputs, Sample* const* outputs, std::uint32_t frames) noexcept {
        for (std::uint32_t c = 0; c < kInputs; ++c) {
            units_[c].process(inputs[c], outputs[c], frames);
        }
    }
    static Sample input(std::uint32_t channel, std::uint64_t frame) noexcept {
        if (frame % 1009 == 17) {
            return channel == 0 ? std::numeric_limits<T>::max() : std::numeric_limits<T>::lowest();
        }
        return static_cast<Sample>(3.0 * conformance::conformanceSignal(channel, frame));
    }

private:
    std::array<dsp::AdaaClipper<T>, 2> units_{dsp::AdaaClipper<T>{kCurve}, dsp::AdaaClipper<T>{kCurve}};
};

// The header promises exact in place, zero and a cleared history for NaN and infinity (finite
// output throughout, the extremes included), and a reset that seeds the history.
constexpr DspClaims kClipperClaims{.inPlace = true, .finiteDuringNonFinite = true, .resetRecoversFromNonFinite = true};

// Check 7: none, and the reason is the same one most units here give. THE UNIT HAS NO AMOUNT OF ITS
// OWN - its curve is fixed and it clips at +/-1 - so the control a drive rides on belongs to the
// product that feeds it, and a sweep here would be a sweep of the fixture's pre-gain rather than of
// anything the unit exposes. The relation itself IS gated, on exactly that arrangement: see the
// driven clipper in dsp_liveness_test.cpp, whose defect is a clipper that stops shaping.
const conformance::DspLiveness kClipperLiveness = conformance::noSweep("a fixed curve clipping at +/-1: the drive belongs to whatever feeds it, and a "
                 "driven clipper is gated in dsp_liveness_test.cpp");

// ---- ADAA waveshaper ------------------------------------------------------------------------------

/// A shared, prepared asymmetric curve borrowed by two channel histories.
template <class Curve>
class WaveshaperFixture {
public:
    using Sample = float;
    static constexpr std::uint32_t kInputs = 2;
    static constexpr std::uint32_t kOutputs = 2;
    static constexpr const char* kName =
        std::is_same_v<Curve, dsp::PiecewiseCurve> ? "AdaaWaveshaper<float, PiecewiseCurve>"
                                                     : "AdaaWaveshaper<float, CubicCurve>";

    base::Status prepare(const base::NonRealtime& nrt, std::uint32_t) {
        constexpr std::array<dsp::CurvePoint, 6> kPoints{
            {{-2.0, -0.7}, {-0.4, -0.3}, {0.0, 0.0}, {0.2, 0.6}, {1.0, 0.9}, {3.0, 1.1}}};
        KEEL_TRY(curve_.prepare(nrt, std::span<const dsp::CurvePoint>(kPoints)));
        for (auto& unit : units_) {
            KEEL_TRY(unit.prepare(nrt, curve_));
        }
        return {};
    }
    void reset() noexcept {
        for (auto& unit : units_) {
            unit.reset();
        }
    }
    void process(const Sample* const* inputs, Sample* const* outputs, std::uint32_t frames) noexcept {
        for (std::uint32_t c = 0; c < kInputs; ++c) {
            units_[c].process(inputs[c], outputs[c], frames);
        }
    }
    static Sample input(std::uint32_t channel, std::uint64_t frame) noexcept {
        return static_cast<Sample>(4.0 * conformance::conformanceSignal(channel, frame));
    }

private:
    Curve curve_;
    std::array<dsp::AdaaWaveshaper<float, Curve>, 2> units_{};
};

// Documented: exact in place, zero and a reset history for non-finite input, reset seeds the history.
const conformance::DspLiveness kWaveshaperLiveness = conformance::noSweep("the CURVE is the amount and the caller prepares it; the unit applies whatever it "
                 "was given and has no control of its own to sweep");
constexpr DspClaims kWaveshaperClaims{.inPlace = true, .finiteDuringNonFinite = true, .resetRecoversFromNonFinite = true};

} // namespace

KEEL_TEST(conformance_dsp_adaa_clipper_conforms_in_float_and_double) {
    const DspRun run{.maxFrames = 256, .totalFrames = 4096};
    conformance::runDspUnitConformance<ClipperFixture<float, dsp::ClipCurve::Hard>>(ctx, kClipperClaims, run, kClipperLiveness);
    conformance::runDspUnitConformance<ClipperFixture<float, dsp::ClipCurve::SoftCubic>>(ctx, kClipperClaims, run, kClipperLiveness);
    conformance::runDspUnitConformance<ClipperFixture<double, dsp::ClipCurve::Hard>>(ctx, kClipperClaims, run, kClipperLiveness);
    conformance::runDspUnitConformance<ClipperFixture<double, dsp::ClipCurve::SoftCubic>>(ctx, kClipperClaims, run, kClipperLiveness);
}

KEEL_TEST(conformance_dsp_adaa_waveshaper_conforms_with_piecewise_and_cubic_curves) {
    const DspRun run{.maxFrames = 256, .totalFrames = 4096};
    conformance::runDspUnitConformance<WaveshaperFixture<dsp::PiecewiseCurve>>(ctx, kWaveshaperClaims, run, kWaveshaperLiveness);
    conformance::runDspUnitConformance<WaveshaperFixture<dsp::CubicCurve>>(ctx, kWaveshaperClaims, run, kWaveshaperLiveness);
}

namespace {

// ---- FDN reverb -----------------------------------------------------------------------------------

/// Stereo in and out with settings changed at fixed frames counted from reset: the process call is
/// split at each scripted frame, which is the one thing the unit's determinism contract asks of a
/// caller ("a function of ... the frames at which setSettings() was called"). A setting lands between
/// two control ticks and a later one freezes the tail and narrows it.
class ReverbFixture {
public:
    using Sample = float;
    static constexpr std::uint32_t kInputs = 2;
    static constexpr std::uint32_t kOutputs = 2;
    static constexpr const char* kName = "FdnReverb";

    base::Status prepare(const base::NonRealtime& nrt, std::uint32_t maxFrames) {
        dsp::FdnReverbConfig config;
        config.sampleRate = 48000.0;
        config.maxFrames = maxFrames;
        config.lineCount = 8;
        config.maxSize = 1.5;
        config.maxPreDelaySeconds = 0.05;
        config.seed = 11;
        KEEL_TRY(reverb_.prepare(nrt, config));
        reset();
        return {};
    }
    void reset() noexcept {
        // Stored before reset() so the smoothers jump to the first settings, as they do after prepare.
        reverb_.setSettings(settings(0));
        reverb_.reset();
    }
    void process(const Sample* const* inputs, Sample* const* outputs, std::uint32_t frames) noexcept {
        std::uint32_t done = 0;
        while (done < frames) {
            const std::uint64_t position = reverb_.position();
            std::uint32_t chunk = frames - done;
            for (const std::uint64_t change : kChanges) {
                if (change == position) {
                    reverb_.setSettings(settings(change));
                } else if (change > position && change - position < chunk) {
                    chunk = static_cast<std::uint32_t>(change - position);
                }
            }
            reverb_.process(inputs[0] + done, inputs[1] + done, outputs[0] + done, outputs[1] + done, chunk);
            done += chunk;
        }
    }
    static Sample input(std::uint32_t channel, std::uint64_t frame) noexcept {
        return static_cast<Sample>(0.5 * conformance::conformanceSignal(channel, frame, 0.004));
    }

    static constexpr double kSampleRate = 48000.0;
    /// Liveness (check 7): the decay time, which is this unit's own amount - longer decay, more
    /// energy standing in the network. Setting it also SUPPRESSES the scripted settings changes
    /// above, for the same reason the processor template strips a model's automation before it
    /// sweeps: what differs between two swept renders has to be the control and nothing else. Those
    /// changes freeze the network at frame 2941, and a frozen reverb is lossless and deaf to its
    /// decay time - sweeping through that would measure the freeze five times.
    void setSweptControl(double decaySeconds) noexcept {
        sweptDecay_ = static_cast<float>(decaySeconds);
        reverb_.setSettings(settings(0));
        reverb_.reset();
    }
    /// Check 8: the same decay changed while the network rings, which is what automation does to it.
    /// setSettings() is the unit's realtime entry point - the value lands at the next control tick
    /// and glides over kSmoothingSeconds - and unlike setSweptControl nothing is reset.
    void moveControl(double decaySeconds) noexcept {
        sweptDecay_ = static_cast<float>(decaySeconds);
        reverb_.setSettings(settings(0));
    }

private:
    static constexpr std::array<std::uint64_t, 2> kChanges{1517, 2941};

    [[nodiscard]] dsp::FdnReverbSettings settings(std::uint64_t change) const noexcept {
        dsp::FdnReverbSettings value;
        value.decaySeconds = 1.3f;
        value.modulationDepth = 1.0f;
        value.modulationHz = 1.7f;
        if (sweptDecay_ > 0.0f) {
            value.decaySeconds = sweptDecay_;
            return value; // swept: one thing moves, and it is the decay
        }
        if (change >= kChanges[0]) {
            value.size = 0.6f;
            value.preDelaySeconds = 0.012f;
            value.diffusion = 0.95f;
            value.dampingHz = 2500.0f;
        }
        if (change >= kChanges[1]) {
            value.freeze = true;
            value.width = 0.3f;
        }
        return value;
    }

    dsp::FdnReverb reverb_;
    float sweptDecay_ = 0.0f; ///< 0 means "not swept": run the scripted changes above
};

// Documented: exact in-place aliasing, non-finite input replaced by zero (so the wet output stays
// finite), reset clears every ring and state. The settle is zero: the output never leaves the finite.
constexpr DspClaims kReverbClaims{.inPlace = true, .finiteDuringNonFinite = true, .resetRecoversFromNonFinite = true};

/// Check 7 for the reverb: more decay, more reverb. The band sits above the programme's two tones
/// (192 and 455 Hz at this rate) and below the damping shelf's default, so what is measured is the
/// network's own energy rather than the input standing in it. No floor against the input: this unit
/// writes the WET SIGNAL ONLY and the product mixes it, so its output is legitimately below what it
/// was given at every setting - the case the header names as a reason NaN exists.
const conformance::DspLiveness kReverbLiveness{
    .lowHz = 600.0,
    .highHz = 4000.0,
    .sweep = {0.2, 0.5, 1.0, 2.0, 4.0}, // seconds of T60, well inside the unit's 0.1 to 60
    .maxFallDb = 1.0,
    // Both sides, measured rather than chosen: the sweep reads -55.0, -53.9, -51.5, -48.2, -45.1 dB,
    // which is 9.9 dB of rise with a smallest step of +1.1 dB and no fall anywhere. A decay control
    // that stopped working would read the same level five times - a rise of 0. So 3 dB separates 9.9
    // from 0.0 with room on both sides, and 1 dB of fall tolerance sits 2.1 dB from the smallest
    // legitimate step. Neither number is a default worth copying to another unit.
    .minRiseDb = 3.0,
    // A DECAY TIME NEEDS A RENDER LONGER THAN ITSELF. The conformance run is 6000 frames - 125 ms -
    // and over 125 ms a T60 of 0.2 s and one of 4 s have accumulated almost the same energy, because
    // neither tail has had time to stand up: measured that way the sweep rises 1.5 dB and the check
    // fails, which is what it did to this declaration on its first run. Two seconds is longer than
    // the longest decay swept, so every point is at or near its own steady state.
    .totalFrames = 96000,
    // Check 8: the decay jumps between 0.2 s and 4 s while the network rings, through setSettings(),
    // the unit's own realtime entry point. The spacing is four times kSmoothingSeconds - 80 ms, 3840
    // frames here - so every jump lands on a decay that has finished gliding before the next leaves
    // it, and each render is 9 x 15360 frames. The allowance is the default, and its two sides are:
    // this reverb's worst jump reads +0.9 dB, and 224 ms after the jump rather than at it, where a
    // transient would sit; against +32 dB and more for the direct-form filters. NOT VERIFIED: no
    // reverb defect of this class has been built to read the other side here, so that side is
    // borrowed from the filters.
    .motion = {.jumpSpacingFrames = 15360},
};

} // namespace

KEEL_TEST(conformance_dsp_fdn_reverb_conforms_with_settings_changed_mid_block) {
    const DspRun run{.maxFrames = 512, .totalFrames = 6000};
    conformance::runDspUnitConformance<ReverbFixture>(ctx, kReverbClaims, run, kReverbLiveness);
}

namespace {

// ---- Loudness meter -------------------------------------------------------------------------------

constexpr double kMeterRate = 11025.0; // a hop of 1 103 frames in slices of 110 and 111

/// A stereo meter at 11 025 Hz with a surround weight on the right channel. The integration is
/// restarted, paused and continued at fixed frames counted from reset, the process call split there.
/// Observations: momentary, short-term, integrated, loudness range, both maxima, integration seconds.
class LoudnessFixture {
public:
    using Sample = float;
    static constexpr std::uint32_t kInputs = 2;
    static constexpr std::uint32_t kOutputs = 0;
    static constexpr std::uint32_t kObservations = 7;
    static constexpr const char* kName = "LoudnessMeter";

    base::Status prepare(const base::NonRealtime& nrt, std::uint32_t) {
        KEEL_TRY(meter_.prepare(nrt, dsp::LoudnessMeter::Config{kMeterRate, 2}));
        meter_.setChannelWeight(1, 1.41);
        return {};
    }
    void reset() noexcept {
        meter_.reset();
        meter_.setIntegrationEnabled(true);
    }
    void process(const Sample* const* inputs, Sample* const*, std::uint32_t frames) noexcept {
        std::uint32_t done = 0;
        while (done < frames) {
            const std::uint64_t position = meter_.framesSinceReset();
            std::uint32_t chunk = frames - done;
            for (std::size_t i = 0; i < kEvents.size(); ++i) {
                if (kEvents[i] == position) {
                    apply(i);
                } else if (kEvents[i] > position && kEvents[i] - position < chunk) {
                    chunk = static_cast<std::uint32_t>(kEvents[i] - position);
                }
            }
            const std::array<const Sample*, 2> channels{inputs[0] + done, inputs[1] + done};
            meter_.process(channels.data(), chunk);
            done += chunk;
        }
    }
    void observe(std::span<double> values) const noexcept {
        const dsp::LoudnessReadings readings = meter_.readings();
        values[0] = readings.momentary;
        values[1] = readings.shortTerm;
        values[2] = readings.integrated;
        values[3] = readings.loudnessRange;
        values[4] = readings.maxMomentary;
        values[5] = readings.maxShortTerm;
        values[6] = readings.integrationSeconds;
    }
    static Sample input(std::uint32_t channel, std::uint64_t frame) noexcept {
        return static_cast<Sample>(0.8 * conformance::conformanceSignal(channel, frame, 0.021));
    }

private:
    // Restart the integration, pause it, continue it.
    static constexpr std::array<std::uint64_t, 3> kEvents{2003, 4001, 6007};

    void apply(std::size_t event) noexcept {
        if (event == 0) {
            meter_.resetIntegration();
        } else {
            meter_.setIntegrationEnabled(event == 2);
        }
    }

    dsp::LoudnessMeter meter_;
};

// Documented: a non-finite sample makes the momentary and short-term readings non-finite until their
// windows have passed it (3 s), never reaches the integrated loudness, the range or the maxima, and
// the filters restart at the next hop (one hop). The loudness range is defined from the first
// short-term value that is clean again (one more hop); a third hop is margin for the slice grid.
// reset() clears filters, windows, maxima and the integration. In place does not apply (no outputs).
// A meter's result is a READING, not a signal: it writes no output at all, so there is nothing for a
// band level to measure and nothing a sweep could move. Its liveness is its observations, which
// checks 2 and 4 already compare bit for bit at every call boundary.
const conformance::DspLiveness kMeterLiveness = conformance::noSweep("a meter writes no output: its result is an observation, which checks 2 and 4 "
                 "compare bit for bit at every call boundary");
const DspClaims kLoudnessClaims{.finiteAfterNonFinite = true,
                                .nonFiniteSettleFrames = static_cast<std::uint32_t>(3.0 * kMeterRate) + 3 * 1103,
                                .resetRecoversFromNonFinite = true};

// ---- True-peak detector ---------------------------------------------------------------------------

/// The per-sample readings of two channels at 44.1 kHz (4x): output = tick(channel, input).
template <class T>
class TruePeakTickFixture {
public:
    using Sample = T;
    static constexpr std::uint32_t kInputs = 2;
    static constexpr std::uint32_t kOutputs = 2;
    static constexpr const char* kName = sizeof(T) == 4 ? "TruePeakDetector<float> ticks" : "TruePeakDetector<double> ticks";

    base::Status prepare(const base::NonRealtime& nrt, std::uint32_t) { return detector_.prepare(nrt, 44100.0, 2); }
    void reset() noexcept { detector_.reset(); }
    void process(const Sample* const* inputs, Sample* const* outputs, std::uint32_t frames) noexcept {
        for (std::uint32_t c = 0; c < kInputs; ++c) {
            for (std::uint32_t f = 0; f < frames; ++f) {
                outputs[c][f] = detector_.tick(c, inputs[c][f]);
            }
        }
    }
    static Sample input(std::uint32_t channel, std::uint64_t frame) noexcept {
        return static_cast<Sample>(1.2 * conformance::conformanceSignal(channel, frame, 0.21));
    }

private:
    dsp::TruePeakDetector<T> detector_;
};

// Documented: a non-finite input reads +infinity for its own tick and enters the history as zero, so
// later readings stay finite (settle 0; not finite during); reset clears every history. In place is
// the fixture's loop, not the unit's API, so it is not claimed.
constexpr DspClaims kTruePeakTickClaims{.finiteAfterNonFinite = true, .resetRecoversFromNonFinite = true};

/// The run API: process(channel, run) returns the largest reading of the run; the fixture keeps the
/// running maximum per channel, which no partition may change. A meter shape (no outputs).
class TruePeakRunFixture {
public:
    using Sample = float;
    static constexpr std::uint32_t kInputs = 2;
    static constexpr std::uint32_t kOutputs = 0;
    static constexpr std::uint32_t kObservations = 2;
    static constexpr const char* kName = "TruePeakDetector<float> runs";

    base::Status prepare(const base::NonRealtime& nrt, std::uint32_t) {
        KEEL_TRY(detector_.prepare(nrt, 96000.0, 2));
        reset();
        return {};
    }
    void reset() noexcept {
        detector_.reset();
        peaks_ = {};
    }
    void process(const Sample* const* inputs, Sample* const*, std::uint32_t frames) noexcept {
        for (std::uint32_t c = 0; c < kInputs; ++c) {
            const float peak = detector_.process(c, inputs[c], frames);
            peaks_[c] = peak > peaks_[c] ? peak : peaks_[c];
        }
    }
    void observe(std::span<double> values) const noexcept {
        values[0] = static_cast<double>(peaks_[0]);
        values[1] = static_cast<double>(peaks_[1]);
    }
    static Sample input(std::uint32_t channel, std::uint64_t frame) noexcept {
        return static_cast<Sample>(conformance::conformanceSignal(channel, frame, 0.13));
    }

private:
    dsp::TruePeakDetector<float> detector_;
    std::array<float, 2> peaks_{};
};

// The running maximum holds +infinity once a non-finite sample was read, as documented, so only the
// reset is claimed.
constexpr DspClaims kTruePeakRunClaims{.resetRecoversFromNonFinite = true};

} // namespace

KEEL_TEST(conformance_dsp_loudness_meter_readings_conform_across_its_integration_controls) {
    const DspRun run{.maxFrames = 1024, .totalFrames = 44100};
    // The settle derivation above assumes this hop.
    const base::NonRealtime nrt;
    dsp::LoudnessMeter meter;
    const bool prepared = meter.prepare(nrt, dsp::LoudnessMeter::Config{kMeterRate, 2}).ok();
    KEEL_REQUIRE(prepared);
    KEEL_CHECK_EQ(meter.hopFrames(), 1103u);
    conformance::runDspUnitConformance<LoudnessFixture>(ctx, kLoudnessClaims, run, kMeterLiveness);
}

KEEL_TEST(conformance_dsp_true_peak_detector_conforms_per_sample_and_per_run) {
    const DspRun run{.maxFrames = 256, .totalFrames = 4096};
    conformance::runDspUnitConformance<TruePeakTickFixture<float>>(ctx, kTruePeakTickClaims, run, kMeterLiveness);
    conformance::runDspUnitConformance<TruePeakTickFixture<double>>(ctx, kTruePeakTickClaims, run, kMeterLiveness);
    conformance::runDspUnitConformance<TruePeakRunFixture>(ctx, kTruePeakRunClaims, run, kMeterLiveness);
}

namespace {

// ---- Oversampler ----------------------------------------------------------------------------------

/// Two channels up by `kFactor`, a memoryless saturator at the inner rate, and down again. With 31
/// taps the 4x cascade pads its round trip by two inner samples and the 8x one by six, so the padding
/// line runs too. Float and double (KR-02 of the Electrical Abstractions work, 2026-12-10).
template <std::uint32_t kFactor, class SampleType = float>
class OversamplerFixture {
public:
    using Sample = SampleType;
    static constexpr std::uint32_t kInputs = 2;
    static constexpr std::uint32_t kOutputs = 2;
    static constexpr bool kDouble = std::same_as<Sample, double>;
    static constexpr const char* kName =
        kFactor == 2 ? (kDouble ? "Oversampler 2x (double)" : "Oversampler 2x")
                     : (kFactor == 4 ? (kDouble ? "Oversampler 4x (double)" : "Oversampler 4x")
                                     : (kDouble ? "Oversampler 8x (double)" : "Oversampler 8x"));

    base::Status prepare(const base::NonRealtime& nrt, std::uint32_t maxFrames) {
        oversampler_.prepare(nrt, 2, kFactor, maxFrames, 31, 8.0);
        inner_.assign(std::size_t{maxFrames} * kFactor, Sample(0));
        return {};
    }
    void reset() noexcept { oversampler_.reset(); }
    void process(const Sample* const* inputs, Sample* const* outputs, std::uint32_t frames) noexcept {
        for (std::uint32_t c = 0; c < kInputs; ++c) {
            oversampler_.up(c, inputs[c], frames, inner_.data());
            for (std::uint32_t i = 0; i < frames * kFactor; ++i) {
                const Sample x = Sample(1.5) * inner_[i];
                inner_[i] = x / (Sample(1) + (x < Sample(0) ? -x : x));
            }
            oversampler_.down(c, inner_.data(), frames, outputs[c]);
        }
    }
    static Sample input(std::uint32_t channel, std::uint64_t frame) noexcept {
        return static_cast<Sample>(1.5 * conformance::conformanceSignal(channel, frame, 0.09));
    }
    [[nodiscard]] std::uint32_t padFrames() const noexcept { return oversampler_.padFrames(); }

private:
    dsp::BasicOversampler<Sample> oversampler_;
    std::vector<Sample> inner_;
};

// The dsp convention (docs/DSP_DESIGN.md section 1) makes reset() the unit's state reset, and the
// header states every output frame is a function of the input stream only. It documents no
// non-finite policy, so only the recovery through reset is claimed; in place does not apply (the
// two sides run at different rates).
// The factor is a compile-time shape, not an amount, and the unit's whole job is to give back what
// it was given: "more of it" has no meaning a band level could read, and a rise would be a defect.
const conformance::DspLiveness kTransparentLiveness = conformance::noSweep("a rate conversion has no strength: its contract is to return what it was given, "
                 "so a level that RISES with it would be the defect");
constexpr DspClaims kOversamplerClaims{.resetRecoversFromNonFinite = true};

// ---- Rate converter -------------------------------------------------------------------------------

/// Two channels up 1:2 and down 2:1 through one shared plan per direction, a whole block per call.
/// The converters deliver when their lookahead allows; the fixture queues what they produced and
/// emits stream frame t as produced sample t - latency (zero before), with the latency derived from
/// the plans: up = radius, down = radius / 2 at the lower rate. An underflow emits NaN, which no
/// comparison would forgive.
class RateConverterFixture {
public:
    using Sample = float;
    static constexpr std::uint32_t kInputs = 2;
    static constexpr std::uint32_t kOutputs = 2;
    static constexpr const char* kName = "RateConverter<float> 1:2 then 2:1";

    base::Status prepare(const base::NonRealtime& nrt, std::uint32_t maxFrames) {
        KEEL_TRY(upPlan_.prepare(nrt, 1, 2));
        KEEL_TRY(downPlan_.prepare(nrt, 2, 1));
        for (std::uint32_t c = 0; c < kInputs; ++c) {
            KEEL_TRY(up_[c].prepare(nrt, upPlan_));
            KEEL_TRY(down_[c].prepare(nrt, downPlan_));
            queue_[c].assign(std::size_t{maxFrames} + 8, 0.0f);
        }
        high_.assign(2 * std::size_t{maxFrames} + 8, 0.0f);
        low_.assign(std::size_t{maxFrames} + 8, 0.0f);
        latency_ = upPlan_.lookaheadInputFrames() + downPlan_.lookaheadInputFrames() / 2;
        reset();
        return {};
    }
    void reset() noexcept {
        for (std::uint32_t c = 0; c < kInputs; ++c) {
            up_[c].reset();
            down_[c].reset();
            head_[c] = 0;
            count_[c] = 0;
        }
        frame_ = 0;
    }
    void process(const Sample* const* inputs, Sample* const* outputs, std::uint32_t frames) noexcept {
        for (std::uint32_t c = 0; c < kInputs; ++c) {
            std::uint32_t consumed = 0;
            while (consumed < frames) {
                const auto up = up_[c].process(std::span<const float>(inputs[c] + consumed, frames - consumed), high_);
                if (up.error.isSet() || (up.consumed == 0 && up.produced == 0)) {
                    break;
                }
                consumed += up.consumed;
                std::uint32_t used = 0;
                while (used < up.produced) {
                    const auto down = down_[c].process(std::span<const float>(high_.data() + used, up.produced - used), low_);
                    if (down.error.isSet() || (down.consumed == 0 && down.produced == 0)) {
                        break;
                    }
                    used += down.consumed;
                    push(c, down.produced);
                }
            }
            for (std::uint32_t f = 0; f < frames; ++f) {
                outputs[c][f] = frame_ + f < latency_ ? 0.0f : pop(c);
            }
        }
        frame_ += frames;
    }
    static Sample input(std::uint32_t channel, std::uint64_t frame) noexcept {
        return static_cast<Sample>(0.7 * conformance::conformanceSignal(channel, frame, 0.17));
    }
    [[nodiscard]] std::uint32_t latency() const noexcept { return latency_; }

private:
    void push(std::uint32_t channel, std::uint32_t produced) noexcept {
        std::vector<float>& queue = queue_[channel];
        for (std::uint32_t i = 0; i < produced && count_[channel] < queue.size(); ++i) {
            queue[(head_[channel] + count_[channel]) % queue.size()] = low_[i];
            ++count_[channel];
        }
    }
    [[nodiscard]] float pop(std::uint32_t channel) noexcept {
        if (count_[channel] == 0) {
            return std::numeric_limits<float>::quiet_NaN();
        }
        const float value = queue_[channel][head_[channel]];
        head_[channel] = (head_[channel] + 1) % queue_[channel].size();
        --count_[channel];
        return value;
    }

    dsp::RateConversionPlan upPlan_;
    dsp::RateConversionPlan downPlan_;
    std::array<dsp::RateConverter<float>, 2> up_{};
    std::array<dsp::RateConverter<float>, 2> down_{};
    std::array<std::vector<float>, 2> queue_{};
    std::array<std::size_t, 2> head_{};
    std::array<std::size_t, 2> count_{};
    std::vector<float> high_;
    std::vector<float> low_;
    std::uint64_t frame_ = 0;
    std::uint32_t latency_ = 0;
};

// docs/RATE_CONVERSION.md: "Non-finite input propagates; reset discards its history", and reset
// never reads old, unwritten history. Propagation is the documented policy, so finiteness is not
// claimed; spans must not overlap, so in place is not claimed.
constexpr DspClaims kRateConverterClaims{.resetRecoversFromNonFinite = true};

} // namespace

KEEL_TEST(conformance_dsp_oversampler_conforms_at_two_four_and_eight_times_in_float_and_double) {
    const DspRun run{.maxFrames = 256, .totalFrames = 4096};
    const base::NonRealtime nrt;
    OversamplerFixture<4> padded;
    const bool prepared = padded.prepare(nrt, run.maxFrames).ok();
    KEEL_REQUIRE(prepared);
    KEEL_CHECK_EQ(padded.padFrames(), 2u); // the padding line is exercised
    OversamplerFixture<8> padded8;
    KEEL_REQUIRE(padded8.prepare(nrt, run.maxFrames).ok());
    KEEL_CHECK_EQ(padded8.padFrames(), 6u);
    conformance::runDspUnitConformance<OversamplerFixture<2>>(ctx, kOversamplerClaims, run, kTransparentLiveness);
    conformance::runDspUnitConformance<OversamplerFixture<4>>(ctx, kOversamplerClaims, run, kTransparentLiveness);
    conformance::runDspUnitConformance<OversamplerFixture<8>>(ctx, kOversamplerClaims, run, kTransparentLiveness);
    conformance::runDspUnitConformance<OversamplerFixture<2, double>>(ctx, kOversamplerClaims, run, kTransparentLiveness);
    conformance::runDspUnitConformance<OversamplerFixture<4, double>>(ctx, kOversamplerClaims, run, kTransparentLiveness);
    conformance::runDspUnitConformance<OversamplerFixture<8, double>>(ctx, kOversamplerClaims, run, kTransparentLiveness);
}

KEEL_TEST(conformance_dsp_rate_converter_round_trip_conforms) {
    const DspRun run{.maxFrames = 256, .totalFrames = 4096};
    const base::NonRealtime nrt;
    RateConverterFixture probe;
    const bool prepared = probe.prepare(nrt, run.maxFrames).ok();
    KEEL_REQUIRE(prepared);
    KEEL_CHECK_EQ(probe.latency(), 192u); // the delivery delay the processor conformance wrapper observes
    conformance::runDspUnitConformance<RateConverterFixture>(ctx, kRateConverterClaims, run, kTransparentLiveness);
}

namespace {

// ---- Band-limited oscillator ------------------------------------------------------------------------

/// A generator: one output, a frequency moved every 64 frames counted from reset (a vibrato around
/// 1 234.5 Hz at 48 kHz), a pulse width of 0.3, and a restart at a quarter turn. The run is split at
/// the retune frames, since set() applies from the next tick. `kBackward` drives the same vibrato
/// through setIncrement() with the sign flipped, so the phase runs backwards through every check.
template <dsp::Waveform kWaveform, bool kBackward = false>
class OscillatorFixture {
public:
    using Sample = float;
    static constexpr std::uint32_t kInputs = 0;
    static constexpr std::uint32_t kOutputs = 1;
    static constexpr const char* kName =
        kWaveform == dsp::Waveform::Sine
            ? (kBackward ? "PolyBlepOscillator sine, backward" : "PolyBlepOscillator sine")
            : (kWaveform == dsp::Waveform::Saw
                   ? (kBackward ? "PolyBlepOscillator saw, backward" : "PolyBlepOscillator saw")
                   : (kWaveform == dsp::Waveform::Pulse
                          ? (kBackward ? "PolyBlepOscillator pulse, backward" : "PolyBlepOscillator pulse")
                          : (kBackward ? "PolyBlepOscillator triangle, backward" : "PolyBlepOscillator triangle")));

    base::Status prepare(const base::NonRealtime&, std::uint32_t) {
        oscillator_.setWaveform(kWaveform);
        oscillator_.setPulseWidth(0.3f);
        reset();
        return {};
    }
    void reset() noexcept {
        oscillator_.reset(0.25);
        frame_ = 0;
    }
    void process(const Sample* const*, Sample* const* outputs, std::uint32_t frames) noexcept {
        std::uint32_t done = 0;
        while (done < frames) {
            if (frame_ % kRetune == 0) {
                const double step = static_cast<double>((frame_ / kRetune) % 16);
                const double hz = 1234.5 + 37.0 * (step < 8.0 ? step : 16.0 - step);
                if constexpr (kBackward) {
                    oscillator_.setIncrement(-hz / 48000.0);
                } else {
                    oscillator_.set(hz, 48000.0);
                }
            }
            const auto untilRetune = static_cast<std::uint32_t>(kRetune - frame_ % kRetune);
            const std::uint32_t chunk = frames - done < untilRetune ? frames - done : untilRetune;
            oscillator_.process(outputs[0] + done, chunk);
            done += chunk;
            frame_ += chunk;
        }
    }
    static Sample input(std::uint32_t, std::uint64_t) noexcept { return 0.0f; }

private:
    static constexpr std::uint64_t kRetune = 64;
    dsp::PolyBlepOscillator oscillator_;
    std::uint64_t frame_ = 0;
};

// A generator takes no input: neither in place nor the non-finite checks apply.
// A generator at a fixed amplitude: its controls are frequency and pulse width, which move WHERE the
// energy is and not how much of it there is. A band fixed in advance would read a retune as a level
// change, which is the opposite of what this check means.
const conformance::DspLiveness kOscillatorLiveness = conformance::noSweep("frequency and width move where the energy sits, not how much there is; a fixed "
                 "band would read a retune as a level change");
constexpr DspClaims kOscillatorClaims{};

// ---- Filters ------------------------------------------------------------------------------------------

/// The four per-sample filters of filters.hpp behind one fixture shape: two channels, one unit each,
/// coefficients re-designed every 32 frames counted from reset where the unit allows it between any
/// two samples (the SVF cutoff and the biquad's peak gain move), fixed otherwise.
template <class Unit>
class FilterFixture {
public:
    using Sample = float;
    static constexpr std::uint32_t kInputs = 2;
    static constexpr std::uint32_t kOutputs = 2;
    static constexpr const char* kName =
        std::is_same_v<Unit, dsp::Svf>
            ? "Svf (moving cutoff)"
            : (std::is_same_v<Unit, dsp::Biquad> ? "Biquad (moving peak)"
                                                 : (std::is_same_v<Unit, dsp::OnePole> ? "OnePole" : "DcBlocker"));

    base::Status prepare(const base::NonRealtime&, std::uint32_t) {
        reset();
        return {};
    }
    void reset() noexcept {
        for (Unit& unit : units_) {
            unit.reset();
        }
        frame_ = 0;
    }
    void process(const Sample* const* inputs, Sample* const* outputs, std::uint32_t frames) noexcept {
        for (std::uint32_t f = 0; f < frames; ++f, ++frame_) {
            if (frame_ % 32 == 0) {
                design(static_cast<double>((frame_ / 32) % 24));
            }
            for (std::uint32_t c = 0; c < kInputs; ++c) {
                outputs[c][f] = tick(units_[c], c, inputs[c][f]);
            }
        }
    }
    static Sample input(std::uint32_t channel, std::uint64_t frame) noexcept {
        // A DC offset, so the DC blocker has something to remove.
        return static_cast<Sample>(0.1 + 0.6 * conformance::conformanceSignal(channel, frame, 0.031));
    }

private:
    void design(double step) noexcept {
        const double sweep = step < 12.0 ? step : 24.0 - step;
        for (Unit& unit : units_) {
            if constexpr (std::is_same_v<Unit, dsp::Svf>) {
                unit.set(300.0 + 400.0 * sweep, 2.5, 48000.0);
            } else if constexpr (std::is_same_v<Unit, dsp::Biquad>) {
                unit.setCoefficients(dsp::BiquadCoefficients::peaking(2200.0, 1.4, 48000.0, -12.0 + 2.0 * sweep));
            } else if constexpr (std::is_same_v<Unit, dsp::OnePole>) {
                if (step == 0.0) {
                    unit.set(900.0f, 48000.0);
                }
            } else if (step == 0.0) {
                unit.configure(20.0f, 48000.0);
            }
        }
    }
    [[nodiscard]] static float tick(Unit& unit, std::uint32_t channel, float x) noexcept {
        if constexpr (std::is_same_v<Unit, dsp::Svf>) {
            const dsp::SvfOut out = unit.tick(x);
            return channel == 0 ? out.lp : out.bp;
        } else if constexpr (std::is_same_v<Unit, dsp::OnePole>) {
            const dsp::OnePole::Out out = unit.tick(x);
            return channel == 0 ? out.lp : out.hp;
        } else {
            return unit.tick(x);
        }
    }

    std::array<Unit, 2> units_{};
    std::uint64_t frame_ = 0;
};

// Each header documents reset() as clearing the state and keeping the coefficients; none documents a
// non-finite policy (a NaN stays in a recursive state), so only the recovery through reset is claimed.
// The fixture's loop, not the unit, would be tested in place.
// Four units behind one fixture, and their controls are not commensurable - an SVF cutoff, a
// biquad's peak gain, a one-pole's coefficient, a DC blocker with nothing at all. A sweep needs one
// control with one meaning, so the per-unit sweep is a fixture of its own: CornerFixture below
// sweeps and moves the SVF's and the biquad's lowpass corner.
const conformance::DspLiveness kFilterLiveness = conformance::noSweep("one fixture over four units whose controls have no common meaning; each unit's "
                 "corner is swept and moved on its own in conformance_dsp_filter_corners_conform_swept_and_moving");
constexpr DspClaims kFilterClaims{.resetRecoversFromNonFinite = true};

// ---- Filters with a swept and moving corner -------------------------------------------------------------

/// A filter per channel whose corner is the control: swept at rest by check 7 and moved by check 8.
/// All four units of filters.hpp behind one fixture, so the relations read every form on the same
/// input, the same kind of sweep and the same jumps: the Svf, the Biquad and the OnePole as lowpasses,
/// the DcBlocker as the highpass it is. White noise, because a corner moves a level only where the
/// input has energy on both sides of it, and white noise has energy everywhere.
template <class Unit>
class CornerFixture {
public:
    using Sample = float;
    static constexpr std::uint32_t kInputs = 2;
    static constexpr std::uint32_t kOutputs = 2;
    static constexpr double kSampleRate = 48000.0;
    static constexpr double kQ = 0.7071;
    static constexpr const char* kName = std::is_same_v<Unit, dsp::Svf>      ? "Svf lowpass (swept and moving corner)"
                                         : std::is_same_v<Unit, dsp::Biquad> ? "Biquad lowpass (swept and moving corner)"
                                         : std::is_same_v<Unit, dsp::OnePole> ? "OnePole lowpass (swept and moving corner)"
                                                                              : "DcBlocker highpass (swept and moving corner)";

    base::Status prepare(const base::NonRealtime&, std::uint32_t) {
        design();
        reset();
        return {};
    }
    void reset() noexcept {
        for (Unit& unit : units_) {
            unit.reset();
        }
    }
    /// Check 7: the corner of a fresh unit. Both headers keep the design through reset().
    void setSweptControl(double hz) noexcept {
        hz_ = hz;
        design();
    }
    /// Check 8: the corner re-designed between two samples of a running unit, which both headers
    /// allow and which is all a product does to either when its cutoff is automated.
    void moveControl(double hz) noexcept {
        hz_ = hz;
        design();
    }
    void process(const Sample* const* inputs, Sample* const* outputs, std::uint32_t frames) noexcept {
        for (std::uint32_t f = 0; f < frames; ++f) {
            for (std::uint32_t c = 0; c < kInputs; ++c) {
                outputs[c][f] = filtered(units_[c], inputs[c][f]);
            }
        }
    }
    static Sample input(std::uint32_t channel, std::uint64_t frame) noexcept {
        return static_cast<Sample>(conformance::conformanceNoise(channel, frame));
    }

private:
    void design() noexcept {
        for (Unit& unit : units_) {
            if constexpr (std::is_same_v<Unit, dsp::Svf>) {
                unit.set(hz_, kQ, kSampleRate);
            } else if constexpr (std::is_same_v<Unit, dsp::Biquad>) {
                unit.setCoefficients(dsp::BiquadCoefficients::lowpass(hz_, kQ, kSampleRate));
            } else if constexpr (std::is_same_v<Unit, dsp::OnePole>) {
                unit.set(static_cast<float>(hz_), kSampleRate); // keeps its state, as a product's automation needs
            } else {
                unit.configure(static_cast<float>(hz_), kSampleRate); // keeps its states (filters.hpp)
            }
        }
    }
    [[nodiscard]] static float filtered(Unit& unit, float x) noexcept {
        if constexpr (std::is_same_v<Unit, dsp::Svf> || std::is_same_v<Unit, dsp::OnePole>) {
            return unit.tick(x).lp;
        } else {
            return unit.tick(x);
        }
    }

    std::array<Unit, 2> units_{};
    double hz_ = 1000.0;
};

/// Checks 7 and 8 for a lowpass corner: the higher the corner, the more of the band passes, so the
/// sweep ascends in plain value. The band is the whole audio band, since white noise fills it and
/// the corner decides how much of it survives.
///
/// Both sides of check 7, measured: the sweep reads -47.2, -31.3, -21.3, -11.6 dB for BOTH forms -
/// they are the same filter at rest - which is 35.6 dB of rise with a smallest step of +9.7 dB. A
/// corner that did nothing would read one level four times, a rise of 0. So 6 dB of rise and 1 dB
/// of fall sit far from both.
const conformance::DspLiveness kSvfCornerLiveness{
    .lowHz = 20.0,
    .highHz = 20000.0,
    .sweep = {20.0, 200.0, 2000.0, 20000.0}, // the ends of an audio corner's real range, a decade apart
    .maxFallDb = 1.0,
    .minRiseDb = 6.0,
    // Check 8: the corner jumps between 20 Hz and 20 kHz. 4096 frames is several time constants of
    // the slowest corner - 2Q / (2 pi 20 Hz), 540 frames - so every jump leaves a unit that has
    // arrived. The Svf's worst jump reads +1.0 dB; the Biquad's downward ones +32.2 dB and more.
    .motion = {.jumpSpacingFrames = 4096},
};

/// The same declaration for the Biquad, whose downward jumps fail check 8. It is a FINDING rather
/// than a reason to switch the check off: the jumps still run and print, and the day they stop
/// failing the run says so. filters.hpp documents the behaviour and points a stepped corner at the
/// Svf; keel/dsp/tests/catch/filters_test.cpp measures it hop by hop.
const conformance::DspLiveness kBiquadCornerLiveness = [] {
    conformance::DspLiveness declared = kSvfCornerLiveness;
    declared.motion.finding =
        "TDF2 re-reads its state under the new corner, so a DOWNWARD jump 20000 -> 20 Hz leaves a transient: "
        "lowpass, Q 0.7071, 48 kHz, white noise +-0.5, 8 jumps 4096 frames apart, every downward jump +32 dB or "
        "more above every settled render and every upward one +0.0";
    return declared;
}();

/// The OnePole's corner, swept and moved as the Svf's is (backlog row 70). Both sides of check 7,
/// measured: -42.1, -29.8, -20.2, -11.9 dB, a rise of 30.2 dB with a smallest step of +8.3 - gentler
/// than the Svf's, being first order - against a rise of 0 for a corner that does nothing. Its jumps
/// read +0.0 dB at worst: the TPT form keeps its state across a new corner.
const conformance::DspLiveness kOnePoleCornerLiveness{
    .lowHz = 20.0,
    .highHz = 20000.0,
    .sweep = {20.0, 200.0, 2000.0, 20000.0},
    .maxFallDb = 1.0,
    .minRiseDb = 6.0,
    .motion = {.jumpSpacingFrames = 4096},
};

/// The DcBlocker's corner: the first INVERSE control here (backlog row 70). A highpass removes more of
/// the band the higher its corner, so ordered by increasing effect - more of the band passing - the
/// sweep DESCENDS in plain value. The band is 10-200 Hz, below the corners that matter: white noise has
/// equal energy per hertz, so a band up to 2 kHz is ruled by its top octave, which no corner here
/// touches - the sweep rose 5.5 dB there. Both sides, measured: -54.4, -37.2, -31.0, -30.5 dB, a rise of
/// 23.9 dB whose smallest step, +0.5 dB, is between 20 and 2 Hz, where both pass nearly all of the
/// band; a corner that does nothing rises 0, and one applied the wrong way round falls 6 to 17 dB a
/// step. Its jumps read +0.4 dB at worst; they are 16384 frames apart because a 2 Hz corner's time
/// constant is 80 ms, and the swept renders are 32768 frames so that the window sits past the start.
const conformance::DspLiveness kDcBlockerCornerLiveness{
    .lowHz = 10.0,
    .highHz = 200.0,
    .sweep = {2000.0, 200.0, 20.0, 2.0},
    .maxFallDb = 1.0,
    .minRiseDb = 6.0,
    .totalFrames = 32768,
    .motion = {.jumpSpacingFrames = 16384},
};

} // namespace

KEEL_TEST(conformance_dsp_polyblep_oscillator_conforms_for_every_waveform) {
    const DspRun run{.maxFrames = 256, .totalFrames = 4096};
    conformance::runDspUnitConformance<OscillatorFixture<dsp::Waveform::Sine>>(ctx, kOscillatorClaims, run, kOscillatorLiveness);
    conformance::runDspUnitConformance<OscillatorFixture<dsp::Waveform::Saw>>(ctx, kOscillatorClaims, run, kOscillatorLiveness);
    conformance::runDspUnitConformance<OscillatorFixture<dsp::Waveform::Pulse>>(ctx, kOscillatorClaims, run, kOscillatorLiveness);
    conformance::runDspUnitConformance<OscillatorFixture<dsp::Waveform::Triangle>>(ctx, kOscillatorClaims, run, kOscillatorLiveness);
    // Backwards, through the signed increment: the same contract has to hold with the phase falling.
    conformance::runDspUnitConformance<OscillatorFixture<dsp::Waveform::Saw, true>>(ctx, kOscillatorClaims, run, kOscillatorLiveness);
    conformance::runDspUnitConformance<OscillatorFixture<dsp::Waveform::Pulse, true>>(ctx, kOscillatorClaims, run, kOscillatorLiveness);
    conformance::runDspUnitConformance<OscillatorFixture<dsp::Waveform::Triangle, true>>(ctx, kOscillatorClaims, run, kOscillatorLiveness);
}

KEEL_TEST(conformance_dsp_filters_conform_with_moving_coefficients) {
    const DspRun run{.maxFrames = 256, .totalFrames = 4096};
    conformance::runDspUnitConformance<FilterFixture<dsp::Svf>>(ctx, kFilterClaims, run, kFilterLiveness);
    conformance::runDspUnitConformance<FilterFixture<dsp::Biquad>>(ctx, kFilterClaims, run, kFilterLiveness);
    conformance::runDspUnitConformance<FilterFixture<dsp::OnePole>>(ctx, kFilterClaims, run, kFilterLiveness);
    conformance::runDspUnitConformance<FilterFixture<dsp::DcBlocker>>(ctx, kFilterClaims, run, kFilterLiveness);
}

KEEL_TEST(conformance_dsp_filter_corners_conform_swept_and_moving) {
    const DspRun run{.maxFrames = 256, .totalFrames = 4096};
    conformance::runDspUnitConformance<CornerFixture<dsp::Svf>>(ctx, kFilterClaims, run, kSvfCornerLiveness);
    conformance::runDspUnitConformance<CornerFixture<dsp::Biquad>>(ctx, kFilterClaims, run, kBiquadCornerLiveness);
    conformance::runDspUnitConformance<CornerFixture<dsp::OnePole>>(ctx, kFilterClaims, run, kOnePoleCornerLiveness);
    conformance::runDspUnitConformance<CornerFixture<dsp::DcBlocker>>(ctx, kFilterClaims, run, kDcBlockerCornerLiveness);
}

namespace {

// ---- Delay line ---------------------------------------------------------------------------------------

constexpr double kDelayCentre = 60.0;
constexpr double kDelayDepth = 37.25;
constexpr double kDelaySpread = 3.5; ///< channel 1 reads this much further back

/// A write then a Hermite read per frame on two channels, the delay swept by a triangle over 4 096
/// frames counted from reset (fractional delays between 22.75 and 100.75 frames).
class DelayLineFixture {
public:
    using Sample = float;
    static constexpr std::uint32_t kInputs = 2;
    static constexpr std::uint32_t kOutputs = 2;
    static constexpr const char* kName = "DelayLine<Hermite4> (swept read)";

    base::Status prepare(const base::NonRealtime& nrt, std::uint32_t) {
        for (auto& line : lines_) {
            KEEL_TRY(line.allocate(nrt, 128));
        }
        reset();
        return {};
    }
    void reset() noexcept {
        for (auto& line : lines_) {
            line.clear();
        }
        frame_ = 0;
    }
    void process(const Sample* const* inputs, Sample* const* outputs, std::uint32_t frames) noexcept {
        for (std::uint32_t f = 0; f < frames; ++f, ++frame_) {
            const double phase = static_cast<double>(frame_ % 4096) / 4096.0;
            const double triangle = phase < 0.5 ? 4.0 * phase - 1.0 : 3.0 - 4.0 * phase;
            for (std::uint32_t c = 0; c < kInputs; ++c) {
                lines_[c].write(inputs[c][f]);
                outputs[c][f] = lines_[c].read(kDelayCentre + kDelayDepth * triangle + kDelaySpread * c);
            }
        }
    }
    static Sample input(std::uint32_t channel, std::uint64_t frame) noexcept {
        return static_cast<Sample>(0.8 * conformance::conformanceSignal(channel, frame, 0.011));
    }

private:
    using Line = dsp::DelayLine<dsp::interp::Hermite4>;
    std::array<Line, 2> lines_{Line{dsp::interp::Hermite4{}}, Line{dsp::interp::Hermite4{}}};
    std::uint64_t frame_ = 0;
};

// The header's read convention says which writes a read touches: taps from floor(head - 1 - d) - 1 to
// + 2 for Hermite4, so a sample leaves every read once more than d + 2 later writes have happened.
// With d at most 100.75 a non-finite sample is out of reach 104 frames after it was written; the
// claim is that bound, not a policy the header lacks. clear() zeros the ring and restarts the head.
const conformance::DspLiveness kDelayLineLiveness = conformance::noSweep("the swept read is a POSITION, not a strength: moving it changes when a sample "
                 "comes back, not how much comes back");
constexpr DspClaims kDelayLineClaims{
    .finiteAfterNonFinite = true, .nonFiniteSettleFrames = 104, .resetRecoversFromNonFinite = true};

} // namespace

KEEL_TEST(conformance_dsp_delay_line_conforms_with_a_swept_fractional_read) {
    const DspRun run{.maxFrames = 256, .totalFrames = 8192};
    conformance::runDspUnitConformance<DelayLineFixture>(ctx, kDelayLineClaims, run, kDelayLineLiveness);
}

namespace {

// ---- Dynamics: shared pieces ------------------------------------------------------------------------

/// Splits a call at scripted frames counted from reset (the unit's position()), calls `apply(event)`
/// exactly at each, and `render(offset, frames)` for every run between; a zero-frame call renders
/// zero frames. The dynamics units read settings at their control ticks, so the frame of the call
/// is what the contract asks a caller to keep fixed.
template <class Apply, class Render>
void splitAtEvents(std::uint64_t position, std::span<const std::uint64_t> events, std::uint32_t frames, Apply&& apply,
                   Render&& render) noexcept {
    if (frames == 0) {
        render(0u, 0u);
        return;
    }
    std::uint32_t done = 0;
    while (done < frames) {
        const std::uint64_t at = position + done;
        std::uint32_t chunk = frames - done;
        for (std::size_t event = 0; event < events.size(); ++event) {
            if (events[event] == at) {
                apply(event + 1);
            } else if (events[event] > at && events[event] - at < chunk) {
                chunk = static_cast<std::uint32_t>(events[event] - at);
            }
        }
        render(done, chunk);
        done += chunk;
    }
}

/// Programme with dynamics: the conformance tones under a burst envelope that restarts every
/// 1 601 frames (offset per channel), from 0.15 of the level up to the full level.
[[nodiscard]] double burst(std::uint32_t channel, std::uint64_t frame, double cyclesPerFrame) noexcept {
    const double decay = 1.0 - static_cast<double>((frame + 400 * channel) % 1601) / 1601.0;
    return (0.15 + 0.85 * decay * decay * decay) * conformance::conformanceSignal(channel, frame, cyclesPerFrame);
}

/// The largest and smallest value observation `index` of fixture F takes over a render in 64-frame
/// blocks: the premise checks (enough reduction, a lookahead that moved) read it.
template <class F>
[[nodiscard]] std::pair<double, double> observedRange(std::uint32_t index, std::uint64_t frames) {
    const base::NonRealtime nrt;
    F fixture;
    std::pair<double, double> range{0.0, 0.0};
    if (!fixture.prepare(nrt, 256).ok()) {
        return range;
    }
    const conformance::BlockPlan plan{"64", {64}};
    const auto render = conformance::renderDsp(fixture, DspRun{.maxFrames = 256}, frames, plan);
    range = {render.observations[index], render.observations[index]};
    for (std::size_t i = 0; i < render.boundaries.size(); ++i) {
        const double value = render.observations[i * F::kObservations + index];
        range.first = value < range.first ? value : range.first;
        range.second = value > range.second ? value : range.second;
    }
    return range;
}

// ---- Linked compressor ------------------------------------------------------------------------------

constexpr std::array<std::uint64_t, 3> kCompressorEvents{1517, 2941, 5003};

/// Stereo, the input as the key. The settings move threshold, ratio (up to infinity), knee (down to a
/// hard knee), detection, link (Max, Mean, Off, Max), attack, release and makeup at scripted frames
/// that fall between control ticks. Observations: the largest and each channel's current reduction,
/// and the latency.
class CompressorFixture {
public:
    using Sample = float;
    static constexpr std::uint32_t kInputs = 2;
    static constexpr std::uint32_t kOutputs = 2;
    static constexpr std::uint32_t kObservations = 4;
    static constexpr const char* kName = "LinkedCompressor (input as key)";

    base::Status prepare(const base::NonRealtime& nrt, std::uint32_t) {
        dsp::LinkedCompressorConfig config;
        config.sampleRate = 48000.0;
        config.channels = 2;
        KEEL_TRY(compressor_.prepare(nrt, config));
        reset();
        return {};
    }
    void reset() noexcept {
        // Stored before reset() so the glides jump to the first settings, as after prepare.
        compressor_.setSettings(settings(0));
        compressor_.reset();
    }
    void process(const Sample* const* inputs, Sample* const* outputs, std::uint32_t frames) noexcept {
        splitAtEvents(
            compressor_.position(), kCompressorEvents, frames,
            [&](std::size_t event) noexcept { compressor_.setSettings(settings(event)); },
            [&](std::uint32_t offset, std::uint32_t count) noexcept {
                const std::array<const float*, 2> in{inputs[0] + offset, inputs[1] + offset};
                const std::array<float*, 2> out{outputs[0] + offset, outputs[1] + offset};
                compressor_.process(in.data(), out.data(), count);
            });
    }
    void observe(std::span<double> values) const noexcept {
        values[0] = static_cast<double>(compressor_.reduction().currentDb);
        values[1] = static_cast<double>(compressor_.reduction(0).currentDb);
        values[2] = static_cast<double>(compressor_.reduction(1).currentDb);
        values[3] = static_cast<double>(compressor_.latency());
    }
    static Sample input(std::uint32_t channel, std::uint64_t frame) noexcept {
        return static_cast<Sample>(burst(channel, frame, 0.0113));
    }

private:
    [[nodiscard]] static dsp::LinkedCompressorSettings settings(std::size_t event) noexcept {
        dsp::LinkedCompressorSettings value;
        value.thresholdDb = -24.0f;
        value.ratio = 5.0f;
        value.kneeDb = 6.0f;
        value.attackSeconds = 0.003f;
        value.releaseSeconds = 0.07f;
        value.rmsSeconds = 0.02f;
        value.makeupDb = 4.0f;
        if (event >= 1) {
            value.thresholdDb = -32.0f;
            value.ratio = 12.0f;
            value.kneeDb = 18.0f;
            value.detection = dsp::LevelDetection::Rms;
            value.link = dsp::ChannelLink::Mean;
            value.makeupDb = 8.0f;
        }
        if (event >= 2) {
            value.link = dsp::ChannelLink::Off;
            value.attackSeconds = 0.0004f;
            value.releaseSeconds = 0.025f;
            value.ratio = std::numeric_limits<float>::infinity();
        }
        if (event >= 3) {
            value.detection = dsp::LevelDetection::Peak;
            value.thresholdDb = -18.0f;
            value.kneeDb = 0.0f;
            value.link = dsp::ChannelLink::Max;
            value.makeupDb = -2.0f;
        }
        return value;
    }

    dsp::LinkedCompressor compressor_;
};

// Frame 1 600 changes the lookahead while the fade of the change at 1 517 runs (a tick at 1 536, a
// 256-frame fade at 48 kHz), so the second change waits for it.
constexpr std::array<std::uint64_t, 4> kKeyedEvents{1517, 1600, 2941, 5003};

/// Quiet stereo audio (inputs 0 and 1, below every knee on its own) keyed by an external stereo key
/// (inputs 2 and 3): kick-like bursts of a 55 Hz body with a noisy click, every 2 400 frames. The key
/// high-pass moves from 150 to 400 Hz, switches off (gliding down to rest) and on again at 90 Hz; the
/// lookahead moves from 3 to 6 ms and, during that fade, to 2 ms. Observations as for
/// CompressorFixture; the latency moves here. kKeyed = false passes no key (the premise check only).
template <bool kKeyed = true>
class KeyedCompressorFixture {
public:
    using Sample = float;
    static constexpr std::uint32_t kInputs = 4;
    static constexpr std::uint32_t kOutputs = 2;
    static constexpr std::uint32_t kObservations = 4;
    static constexpr const char* kName = kKeyed ? "LinkedCompressor (external key, key high-pass, lookahead)"
                                                : "LinkedCompressor (the keyed fixture without its key)";

    base::Status prepare(const base::NonRealtime& nrt, std::uint32_t) {
        dsp::LinkedCompressorConfig config;
        config.sampleRate = 48000.0;
        config.channels = 2;
        config.sidechainChannels = 2;
        config.maxLookaheadSeconds = 0.01;
        KEEL_TRY(compressor_.prepare(nrt, config));
        reset();
        return {};
    }
    void reset() noexcept {
        compressor_.setSettings(settings(0));
        compressor_.reset();
    }
    void process(const Sample* const* inputs, Sample* const* outputs, std::uint32_t frames) noexcept {
        splitAtEvents(
            compressor_.position(), kKeyedEvents, frames,
            [&](std::size_t event) noexcept { compressor_.setSettings(settings(event)); },
            [&](std::uint32_t offset, std::uint32_t count) noexcept {
                const std::array<const float*, 2> audio{inputs[0] + offset, inputs[1] + offset};
                const std::array<const float*, 2> key{inputs[2] + offset, inputs[3] + offset};
                const std::array<float*, 2> out{outputs[0] + offset, outputs[1] + offset};
                compressor_.process(audio.data(), out.data(), count, kKeyed ? key.data() : nullptr);
            });
    }
    void observe(std::span<double> values) const noexcept {
        values[0] = static_cast<double>(compressor_.reduction().currentDb);
        values[1] = static_cast<double>(compressor_.reduction(0).currentDb);
        values[2] = static_cast<double>(compressor_.reduction(1).currentDb);
        values[3] = static_cast<double>(compressor_.latency());
    }
    static Sample input(std::uint32_t channel, std::uint64_t frame) noexcept {
        if (channel < 2) {
            return static_cast<Sample>(0.02 * conformance::conformanceSignal(channel, frame, 0.0091)); // under -34 dBFS
        }
        constexpr double kTwoPi = 6.283185307179586;
        const std::uint64_t beat = (frame + 300 * channel) % 2400;
        const double envelope = std::exp(-static_cast<double>(beat) / 260.0);
        const double body = std::sin(kTwoPi * 55.0 / 48000.0 * static_cast<double>(beat));
        const double click = conformance::conformanceNoise(channel, frame);
        return static_cast<Sample>(envelope * (0.9 * body + 0.4 * click));
    }

private:
    [[nodiscard]] static dsp::LinkedCompressorSettings settings(std::size_t event) noexcept {
        dsp::LinkedCompressorSettings value;
        value.thresholdDb = -20.0f;
        value.ratio = 4.0f;
        value.kneeDb = 8.0f;
        value.attackSeconds = 0.001f;
        value.releaseSeconds = 0.09f;
        value.lookaheadSeconds = 0.003f;
        value.sidechainHighPassHz = 150.0f;
        value.makeupDb = 2.0f;
        if (event >= 1) {
            value.lookaheadSeconds = 0.006f;
            value.sidechainHighPassHz = 400.0f;
            value.thresholdDb = -26.0f; // the knee starts at -30 dB, above the audio's peaks
        }
        if (event >= 2) {
            value.lookaheadSeconds = 0.002f;
        }
        if (event >= 3) {
            value.sidechainHighPassHz = 0.0f;
            value.link = dsp::ChannelLink::Off;
            value.detection = dsp::LevelDetection::Rms;
            value.rmsSeconds = 0.01f;
        }
        if (event >= 4) {
            value.sidechainHighPassHz = 90.0f;
            value.link = dsp::ChannelLink::Mean;
            value.detection = dsp::LevelDetection::Peak;
            value.ratio = 2.5f;
        }
        return value;
    }

    dsp::LinkedCompressor compressor_;
};

// Both documented in linked_compressor.hpp: an output may be the same buffer as any input (in place;
// the key keeps its own buffers here), and a non-finite sample is replaced by zero in the audio and in
// the key (finite output throughout, the burst reaches the key inputs too); reset() clears the rings,
// filters, detectors and readings.
// The check's own shape refuses this one, and correctly. A compressor's effect is a REDUCTION: more
// of it means less output by design, which is exactly the relation check 7 exists to call a defect.
// The same reason `processor::testing::SidechainModel` gives, and the reason a band level is the
// wrong instrument for dynamics - their liveness is the gain reduction they observe, which checks 2
// and 4 already hold to the sample.
const conformance::DspLiveness kDynamicsLiveness = conformance::noSweep("its effect is a reduction: more of it means less output by design, which is the "
                 "shape this check exists to catch, so a band level is the wrong instrument");
constexpr DspClaims kCompressorClaims{.inPlace = true, .finiteDuringNonFinite = true, .resetRecoversFromNonFinite = true};

} // namespace

KEEL_TEST(conformance_dsp_linked_compressor_conforms_with_its_own_key_and_an_external_one) {
    const DspRun run{.maxFrames = 512, .totalFrames = 8192};
    // The premises: enough reduction to exercise the curve and the ballistics, a reduction the external
    // key causes (the same audio without the key is not reduced), and a lookahead that moves.
    const auto own = observedRange<CompressorFixture>(0, run.totalFrames);
    const auto keyed = observedRange<KeyedCompressorFixture<>>(0, run.totalFrames);
    const auto unkeyed = observedRange<KeyedCompressorFixture<false>>(0, run.totalFrames);
    const auto latency = observedRange<KeyedCompressorFixture<>>(3, run.totalFrames);
    std::printf("    reduction up to %.2f dB (input as key), %.2f dB (external key), %.2f dB (the same audio without "
                "the key); latency %.0f to %.0f frames\n",
                own.second, keyed.second, unkeyed.second, latency.first, latency.second);
    KEEL_CHECK(own.second > 6.0);
    KEEL_CHECK(keyed.second > 6.0);
    KEEL_CHECK(unkeyed.second < 0.5);
    KEEL_CHECK_EQ(latency.first, 96.0);
    KEEL_CHECK_EQ(latency.second, 288.0);
    conformance::runDspUnitConformance<CompressorFixture>(ctx, kCompressorClaims, run, kDynamicsLiveness);
    conformance::runDspUnitConformance<KeyedCompressorFixture<>>(ctx, kCompressorClaims, run, kDynamicsLiveness);
}

namespace {

// ---- Lookahead limiter --------------------------------------------------------------------------------

// The first two events are 36 frames apart, in consecutive control intervals.
constexpr std::array<std::uint64_t, 4> kLimiterEvents{1517, 1553, 4001, 6007};

/// Stereo, the burst programme doubled (up to 8 dB over the first ceiling): SamplePeak at 48 kHz with
/// 5 ms of lookahead, or TruePeak at 44.1 kHz with 2 ms and tones near 9 and 22 kHz, whose peaks fall
/// between samples. The ceiling moves from -3 to -9 and -1 dB, the release from 40 to 6 and 250 ms,
/// the link from Max to Off and back. Observations: the largest and each channel's current reduction,
/// and the linear ceiling at the last frame.
template <dsp::LimiterDetection kDetection>
class LimiterFixture {
public:
    using Sample = float;
    static constexpr std::uint32_t kInputs = 2;
    static constexpr std::uint32_t kOutputs = 2;
    static constexpr std::uint32_t kObservations = 4;
    static constexpr bool kTruePeak = kDetection == dsp::LimiterDetection::TruePeak;
    static constexpr const char* kName =
        kTruePeak ? "LookaheadLimiter TruePeak (44.1 kHz, 2 ms)" : "LookaheadLimiter SamplePeak (48 kHz, 5 ms)";

    base::Status prepare(const base::NonRealtime& nrt, std::uint32_t) {
        dsp::LookaheadLimiterConfig config;
        config.sampleRate = kTruePeak ? 44100.0 : 48000.0;
        config.channels = 2;
        config.lookaheadSeconds = kTruePeak ? 0.002 : 0.005;
        config.detection = kDetection;
        KEEL_TRY(limiter_.prepare(nrt, config));
        reset();
        return {};
    }
    void reset() noexcept {
        limiter_.setSettings(settings(0));
        limiter_.reset();
    }
    void process(const Sample* const* inputs, Sample* const* outputs, std::uint32_t frames) noexcept {
        splitAtEvents(
            limiter_.position(), kLimiterEvents, frames,
            [&](std::size_t event) noexcept { limiter_.setSettings(settings(event)); },
            [&](std::uint32_t offset, std::uint32_t count) noexcept {
                const std::array<const float*, 2> in{inputs[0] + offset, inputs[1] + offset};
                const std::array<float*, 2> out{outputs[0] + offset, outputs[1] + offset};
                limiter_.process(in.data(), out.data(), count);
            });
    }
    void observe(std::span<double> values) const noexcept {
        values[0] = static_cast<double>(limiter_.reduction().currentDb);
        values[1] = static_cast<double>(limiter_.reduction(0).currentDb);
        values[2] = static_cast<double>(limiter_.reduction(1).currentDb);
        values[3] = limiter_.ceilingGain();
    }
    static Sample input(std::uint32_t channel, std::uint64_t frame) noexcept {
        return static_cast<Sample>(2.0 * burst(channel, frame, kTruePeak ? 0.21 : 0.037));
    }

private:
    [[nodiscard]] static dsp::LookaheadLimiterSettings settings(std::size_t event) noexcept {
        dsp::LookaheadLimiterSettings value;
        value.ceilingDb = -3.0f;
        value.releaseSeconds = 0.04f;
        value.link = dsp::ChannelLink::Max;
        if (event >= 1) {
            value.ceilingDb = -9.0f;
        }
        if (event >= 2) {
            value.releaseSeconds = 0.006f;
            value.link = dsp::ChannelLink::Off;
        }
        if (event >= 3) {
            value.ceilingDb = -1.0f;
            value.link = dsp::ChannelLink::Max;
        }
        if (event >= 4) {
            value.releaseSeconds = 0.25f;
        }
        return value;
    }

    dsp::LookaheadLimiter limiter_;
};

// Documented in lookahead_limiter.hpp: an output may be the same buffer as any input, a non-finite
// input sample is replaced by zero (finite output throughout), and reset() clears the rings, windows,
// detector, attenuations and readings.
constexpr DspClaims kLimiterClaims{.inPlace = true, .finiteDuringNonFinite = true, .resetRecoversFromNonFinite = true};

} // namespace

KEEL_TEST(conformance_dsp_lookahead_limiter_conforms_in_sample_peak_and_true_peak_modes) {
    const DspRun run{.maxFrames = 512, .totalFrames = 8192};
    using SamplePeak = LimiterFixture<dsp::LimiterDetection::SamplePeak>;
    using TruePeak = LimiterFixture<dsp::LimiterDetection::TruePeak>;
    // The premises: driven over the ceiling, and a ceiling that moved toward -9 dB (retargeted at frame
    // 4 001, before its glide settles) and then toward -1 dB.
    const auto sampleReduction = observedRange<SamplePeak>(0, run.totalFrames);
    const auto trueReduction = observedRange<TruePeak>(0, run.totalFrames);
    const auto ceiling = observedRange<SamplePeak>(3, run.totalFrames);
    std::printf("    reduction up to %.2f dB (SamplePeak) and %.2f dB (TruePeak); ceiling gain %.4f to %.4f\n",
                sampleReduction.second, trueReduction.second, ceiling.first, ceiling.second);
    KEEL_CHECK(sampleReduction.second > 6.0);
    KEEL_CHECK(trueReduction.second > 6.0);
    KEEL_CHECK(ceiling.first < 0.40);
    KEEL_CHECK(ceiling.second > 0.85);
    conformance::runDspUnitConformance<SamplePeak>(ctx, kLimiterClaims, run, kDynamicsLiveness);
    conformance::runDspUnitConformance<TruePeak>(ctx, kLimiterClaims, run, kDynamicsLiveness);
}
