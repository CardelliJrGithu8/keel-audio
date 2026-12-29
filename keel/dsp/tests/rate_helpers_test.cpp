// Two helpers that turn a sample rate into a count, at the rates a host runs - the cross-rate rule of
// docs/TESTING.md (the DSP library's mutation runs OR-009 and OR-010, 2026-10-06). Each expected value is the
// helper's documented rule worked out here, not read back from the helper.

#include <keel/dsp/conversions.hpp>
#include <keel/dsp/true_peak.hpp>
#include <keel/testing/test.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>

using namespace keel;

KEEL_TEST(dsp_seconds_to_frames_counts_the_frames_of_each_rate) {
    // seconds x rate, rounded to the nearest frame with ties upward (conversions.hpp).
    std::uint32_t failures = 0;
    for (const double rate : {44100.0, 48000.0, 88200.0, 96000.0, 192000.0}) {
        for (const double seconds : {0.0125, 0.3, 1.0, 2.5 / 44100.0, 1.5 / 48000.0}) {
            const auto expected = static_cast<dsp::Frames>(std::floor(seconds * rate + 0.5));
            const dsp::Frames frames = dsp::secondsToFrames(seconds, rate);
            if (frames != expected) {
                ++failures;
                std::printf("    %.6f s at %.0f Hz: %d frames, expected %d  <- FAILS\n", seconds, rate, frames, expected);
            }
        }
    }
    std::printf("    25 durations at 5 rates: %u wrong\n", failures);
    KEEL_CHECK_EQ(failures, 0u);
}

KEEL_TEST(dsp_true_peak_oversamples_every_rate_to_at_least_176_4_kilohertz) {
    // ITU-R BS.1770 Annex 2 as true_peak.hpp states it: the smallest of 1, 2 and 4 that brings the rate to 176.4
    // kHz or more (4 below 88.2 kHz, 2 below 176.4 kHz, 1 from there). Both the helper and a prepared detector,
    // whose latency is half a row of taps when it oversamples and none when it does not.
    const base::NonRealtime nrt;
    std::uint32_t failures = 0;
    for (const double rate : {44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0}) {
        std::uint32_t expected = 1;
        while (expected < 4 && static_cast<double>(expected) * rate < 176400.0) {
            expected *= 2;
        }
        dsp::TruePeakDetector<float> detector;
        KEEL_REQUIRE(detector.prepare(nrt, rate, 2).ok());
        const std::uint32_t latency = expected > 1 ? dsp::detail::kTruePeakTapsPerPhase / 2 : 0;
        const bool ok = dsp::detail::truePeakFactor(rate) == expected && detector.factor() == expected &&
                        detector.latency() == latency;
        failures += ok ? 0u : 1u;
        std::printf("    %6.0f Hz: factor %u, the detector's %u (expected %u), latency %u%s\n", rate,
                    dsp::detail::truePeakFactor(rate), detector.factor(), expected, detector.latency(), ok ? "" : "  <- FAILS");
    }
    KEEL_CHECK_EQ(failures, 0u);
}
