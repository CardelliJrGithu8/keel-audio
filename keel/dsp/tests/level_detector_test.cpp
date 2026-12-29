#include <keel/dsp/conversions.hpp>
#include <keel/dsp/level_detector.hpp>
#include <keel/rt/denormals.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <numbers>
#include <vector>

using namespace keel;

namespace {

using Detector = dsp::LevelDetector;
using Settings = dsp::LevelDetectorSettings;

constexpr double kOneMinusInverseE = 1.0 - 1.0 / std::numbers::e;

Detector makeDetector(double rate, const Settings& settings) {
    const base::NonRealtime nrt;
    Detector detector;
    static_cast<void>(detector.prepare(nrt, {rate}));
    detector.setSettings(settings);
    return detector;
}

// Frames from the start of a step until `fraction(frame)` (the part of the step completed after that
// frame's update) first reaches 1 - 1/e, interpolated linearly between the two updates around it. The
// update of frame k completes at time k + 1, so a step of time constant n frames returns n.
template <class Fraction>
double crossingFrames(Fraction fraction, std::uint32_t limit) {
    double previous = 0.0;
    for (std::uint32_t frame = 0; frame < limit; ++frame) {
        const double now = fraction(frame);
        if (now >= kOneMinusInverseE) {
            return static_cast<double>(frame) + (kOneMinusInverseE - previous) / (now - previous);
        }
        previous = now;
    }
    return -1.0;
}

void realtimeDetector(Detector& detector, const Settings& settings, const float* input, std::uint32_t frames) noexcept
    KEEL_RT {
    detector.setSettings(settings);
    for (std::uint32_t frame = 0; frame < frames; ++frame) {
        static_cast<void>(detector.tick(input[frame]));
        static_cast<void>(detector.follow(static_cast<double>(input[frame])));
    }
    detector.reset(0.0);
}

} // namespace

KEEL_TEST(dsp_level_detector_step_fraction_series_matches_expm1) {
    double worst = 0.0;
    for (int i = 0; i <= 20000; ++i) {
        const double u = std::pow(10.0, -9.0 + 10.7 * static_cast<double>(i) / 20000.0); // 1e-9 to 50
        const double expected = -std::expm1(-u);
        const double got = dsp::detail::oneMinusExpNegative(u);
        worst = std::max(worst, std::fabs(got - expected) / expected);
    }
    std::printf("1 - exp(-u) series: worst relative error %.3e over u in [1e-9, 50]\n", worst);
    KEEL_CHECK(worst <= 1.0e-14);
    KEEL_CHECK_EQ(dsp::detail::oneMinusExpNegative(0.0), 0.0);
    KEEL_CHECK_EQ(dsp::detail::oneMinusExpNegative(std::numeric_limits<double>::quiet_NaN()), 0.0);
    KEEL_CHECK_EQ(dsp::detail::oneMinusExpNegative(std::numeric_limits<double>::infinity()), 1.0);
    KEEL_CHECK_EQ(dsp::detail::ballisticStep(0.0, 48000.0), 1.0);
    KEEL_CHECK_EQ(dsp::detail::ballisticStep(-1.0, 48000.0), 1.0);
    KEEL_CHECK_NEAR(dsp::detail::ballisticStep(1.0, 48000.0), -std::expm1(-1.0 / 48000.0), 1.0e-19);

    double worstExponential = 0.0;
    for (int i = -100000; i <= 100000; ++i) {
        const double x = 1.0e-4 * static_cast<double>(i); // -10 to 10
        const double expected = std::exp(x);
        worstExponential = std::max(worstExponential, std::fabs(dsp::detail::exponential(x) - expected) / expected);
    }
    std::printf("exp(x) series: worst relative error %.3e over x in [-10, 10]\n", worstExponential);
    KEEL_CHECK(worstExponential <= 1.0e-14);
    KEEL_CHECK_EQ(dsp::detail::exponential(0.0), 1.0);
    KEEL_CHECK_EQ(dsp::detail::exponential(std::numeric_limits<double>::quiet_NaN()), 1.0);
}

KEEL_TEST(dsp_level_detector_attack_and_release_reach_63_percent_at_their_time_constants) {
    constexpr double kLow = -40.0;
    constexpr double kHigh = -10.0;
    const auto lowAmplitude = static_cast<float>(dsp::exactDbToGain(kLow));
    const auto highAmplitude = static_cast<float>(dsp::exactDbToGain(kHigh));
    double worstError = 0.0;
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        for (const auto& [attack, release] : {std::pair{0.0005f, 0.005f}, std::pair{0.001f, 0.05f},
                                              std::pair{0.01f, 0.1f}, std::pair{0.1f, 1.0f}}) {
            Settings settings;
            settings.attackSeconds = attack;
            settings.releaseSeconds = release;
            Detector detector = makeDetector(rate, settings);
            detector.reset(kLow);
            const double rise = crossingFrames(
                [&](std::uint32_t) { return (static_cast<double>(detector.tick(highAmplitude)) - kLow) / (kHigh - kLow); },
                static_cast<std::uint32_t>(10.0 * rate));
            detector.reset(kHigh);
            const double fall = crossingFrames(
                [&](std::uint32_t) { return (kHigh - static_cast<double>(detector.tick(lowAmplitude))) / (kHigh - kLow); },
                static_cast<std::uint32_t>(10.0 * rate));
            const double riseError = rise - static_cast<double>(attack) * rate;
            const double fallError = fall - static_cast<double>(release) * rate;
            std::printf("ballistics %6.0f Hz: attack %7.4f s measured %9.4f ms (%+.4f samples), release %6.3f s "
                        "measured %10.4f ms (%+.4f samples)\n",
                        rate, static_cast<double>(attack), 1000.0 * rise / rate, riseError,
                        static_cast<double>(release), 1000.0 * fall / rate, fallError);
            worstError = std::max({worstError, std::fabs(riseError), std::fabs(fallError)});
        }
    }
    std::printf("ballistics: worst 63 %% time error %.4f samples\n", worstError);
    // Linear interpolation of an exponential between two samples misplaces the crossing by about
    // 1 / (8 n) samples for a time constant of n samples; the dB conversion adds 1e-5 dB of 30.
    KEEL_CHECK(worstError <= 0.02);
}

KEEL_TEST(dsp_level_detector_rms_average_reaches_63_percent_at_its_time_constant_and_reads_sines) {
    double worstError = 0.0;
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        for (const float average : {0.001f, 0.03f, 0.3f}) {
            Settings settings;
            settings.detection = dsp::LevelDetection::Rms;
            settings.rmsSeconds = average;
            Detector detector = makeDetector(rate, settings);
            const double frames = crossingFrames([&](std::uint32_t) { return detector.power(1.0f); },
                                                 static_cast<std::uint32_t>(10.0 * rate));
            const double error = frames - static_cast<double>(average) * rate;
            std::printf("mean square %6.0f Hz: time constant %.3f s measured %9.4f ms (%+.4f samples)\n", rate,
                        static_cast<double>(average), 1000.0 * frames / rate, error);
            worstError = std::max(worstError, std::fabs(error));
        }
    }
    KEEL_CHECK(worstError <= 0.02);

    // A 997 Hz sine of amplitude 0.5 reads its RMS level, 20 log10(0.5 / sqrt 2), within the ripple a
    // 50 ms mean square leaves at twice the frequency: about +/-0.007 dB. Peak detection with an instant
    // attack and a 1 s release reads the amplitude itself, less a droop between peaks.
    constexpr double kRate = 48000.0;
    constexpr float kAmplitude = 0.5f;
    for (const auto detection : {dsp::LevelDetection::Rms, dsp::LevelDetection::Peak}) {
        Settings settings;
        settings.detection = detection;
        settings.attackSeconds = 0.0f;
        settings.releaseSeconds = detection == dsp::LevelDetection::Rms ? 0.0f : 1.0f;
        settings.rmsSeconds = 0.05f;
        Detector detector = makeDetector(kRate, settings);
        double lowest = 1.0e9;
        double highest = -1.0e9;
        double sum = 0.0;
        constexpr int kFrames = 96000;
        for (int n = 0; n < kFrames; ++n) {
            const double phase = 2.0 * std::numbers::pi * 997.0 * static_cast<double>(n) / kRate;
            const float level = detector.tick(kAmplitude * static_cast<float>(std::sin(phase)));
            if (n >= kFrames / 2) {
                lowest = std::min(lowest, static_cast<double>(level));
                highest = std::max(highest, static_cast<double>(level));
                sum += static_cast<double>(level);
            }
        }
        const double mean = sum / static_cast<double>(kFrames / 2);
        const double expected = 20.0 * std::log10(static_cast<double>(kAmplitude) *
                                                   (detection == dsp::LevelDetection::Rms ? std::sqrt(0.5) : 1.0));
        std::printf("%s level of a 997 Hz sine at -6.02 dBFS: mean %.4f dB (expected %.4f), ripple %.4f dB p-p\n",
                    detection == dsp::LevelDetection::Rms ? "rms" : "peak", mean, expected, highest - lowest);
        KEEL_CHECK(std::fabs(mean - expected) <= (detection == dsp::LevelDetection::Rms ? 0.005 : 0.05));
        KEEL_CHECK(highest - lowest <= (detection == dsp::LevelDetection::Rms ? 0.02 : 0.1));
    }
}

KEEL_TEST(dsp_level_detector_fast_decibel_conversions_stay_within_their_measured_error) {
    // powerToDb over the whole detection range, 1e-18 to 1e12 (-180 to +120 dB).
    double worstLevel = 0.0;
    double worstAt = 0.0;
    for (int i = 0; i <= 300000; ++i) {
        const double power = std::pow(10.0, -17.999 + 29.999 * static_cast<double>(i) / 300000.0);
        const double error = std::fabs(static_cast<double>(Detector::powerToDb(power)) -
                                       10.0 * std::log10(static_cast<double>(static_cast<float>(power))));
        if (error > worstLevel) {
            worstLevel = error;
            worstAt = 10.0 * std::log10(power);
        }
    }
    KEEL_CHECK_EQ(Detector::powerToDb(1.0e-18), Detector::kFloorDb);
    KEEL_CHECK_EQ(Detector::powerToDb(0.0), Detector::kFloorDb);
    KEEL_CHECK_EQ(Detector::powerToDb(1.0), 0.0f);
    // dbToGain over the gains a compressor applies: -120 dB of reduction to +48 dB of makeup.
    double worstGain = 0.0;
    for (int i = 0; i <= 168000; ++i) {
        const float db = -120.0f + 0.001f * static_cast<float>(i);
        const double exact = dsp::exactDbToGain(static_cast<double>(db));
        worstGain = std::max(worstGain, std::fabs(static_cast<double>(dsp::dbToGain(db)) - exact) / exact);
    }
    std::printf("powerToDb: worst error %.3e dB (at %.1f dB); dbToGain: worst relative error %.3e (%.3e dB)\n",
                worstLevel, worstAt, worstGain, 20.0 * std::log10(1.0 + worstGain));
    KEEL_CHECK(worstLevel <= 1.0e-4);
    KEEL_CHECK(worstGain <= 1.0e-6);
}

KEEL_TEST(dsp_level_detector_settings_clamp_and_non_finite_input_counts_as_silence) {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    Settings wild;
    wild.detection = static_cast<dsp::LevelDetection>(7);
    wild.attackSeconds = nan;
    wild.releaseSeconds = 1.0e9f;
    wild.rmsSeconds = -1.0f;
    Detector detector = makeDetector(48000.0, wild);
    KEEL_CHECK(detector.settings().detection == dsp::LevelDetection::Peak);
    KEEL_CHECK_EQ(detector.settings().attackSeconds, 0.0f);
    KEEL_CHECK_EQ(detector.settings().releaseSeconds, Detector::kMaxReleaseSeconds);
    KEEL_CHECK_EQ(detector.settings().rmsSeconds, Detector::kMinRmsSeconds);
    KEEL_CHECK_EQ(detector.attackStep(), 1.0);
    KEEL_CHECK_NEAR(detector.releaseStep(), -std::expm1(-1.0 / (60.0 * 48000.0)), 1.0e-20);

    Settings rms;
    rms.detection = dsp::LevelDetection::Rms;
    detector.setSettings(rms);
    detector.reset();
    KEEL_CHECK_EQ(detector.power(nan), 0.0);
    KEEL_CHECK_EQ(detector.power(std::numeric_limits<float>::infinity()), 0.0);
    KEEL_CHECK_EQ(detector.power(-std::numeric_limits<float>::infinity()), 0.0);
    KEEL_CHECK_EQ(detector.meanSquare(), 0.0);
    const double limited = detector.power(-3.0e38f);
    KEEL_CHECK(limited > 0.0 && limited <= 1.0e12);
    for (int i = 0; i < 100000; ++i) {
        static_cast<void>(detector.tick(i % 2 == 0 ? 1.0e30f : nan));
    }
    KEEL_CHECK(std::isfinite(detector.followed()) && detector.followed() <= 120.0 + 1.0e-3);
}

KEEL_TEST(dsp_level_detector_prepare_validates_and_a_failure_keeps_the_detector) {
    const base::NonRealtime nrt;
    Detector detector;
    KEEL_CHECK(!detector.prepared());
    for (const double rate : {0.0, 7999.0, 768001.0, std::numeric_limits<double>::quiet_NaN()}) {
        KEEL_CHECK(!detector.prepare(nrt, {rate}));
    }
    KEEL_CHECK(!detector.prepared());
    KEEL_REQUIRE(detector.prepare(nrt, {44100.0}));
    Settings settings;
    settings.attackSeconds = 0.02f;
    detector.setSettings(settings);
    static_cast<void>(detector.tick(0.5f));
    const double followed = detector.followed();
    KEEL_CHECK(!detector.prepare(nrt, {1.0e6}));
    KEEL_CHECK_EQ(detector.sampleRate(), 44100.0);
    KEEL_CHECK_EQ(detector.followed(), followed);
    KEEL_CHECK_EQ(detector.settings().attackSeconds, 0.02f);
    // A new rate keeps the settings and rescales the steps.
    KEEL_REQUIRE(detector.prepare(nrt, {88200.0}));
    KEEL_CHECK_EQ(detector.settings().attackSeconds, 0.02f);
    KEEL_CHECK_NEAR(detector.attackStep(), -std::expm1(-1.0 / (static_cast<double>(0.02f) * 88200.0)), 1.0e-18);
    KEEL_CHECK_EQ(detector.followed(), static_cast<double>(Detector::kFloorDb));
}

KEEL_TEST(dsp_level_detector_processing_is_realtime_safe) {
    if (!testing::RealtimeProbe::allocationDetectionAvailable()) {
        KEEL_SKIP("allocation interposition requires Guarded");
    }
    const rt::DenormalGuard denormals;
    Settings a;
    Settings b;
    b.detection = dsp::LevelDetection::Rms;
    b.attackSeconds = 0.3f;
    Detector detector = makeDetector(96000.0, a);
    std::vector<float> input(512);
    for (std::size_t i = 0; i < input.size(); ++i) {
        input[i] = 0.3f * std::sin(0.01f * static_cast<float>(i));
    }
    KEEL_CHECK_REALTIME_SAFE("LevelDetector settings, ticks and reset", [&]() noexcept {
        for (int block = 0; block < 64; ++block) {
            realtimeDetector(detector, (block & 1) != 0 ? a : b, input.data(), 512);
        }
    });
    KEEL_CHECK(std::isfinite(detector.followed()));
}
