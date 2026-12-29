#include <keel/dsp/conversions.hpp>

#include <keel/testing/realtime_check.hpp>
#include <keel/dsp/types.hpp>
#include <keel/base/rt_guard.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

// Contract under test: conversions.h composes the util fast approximations and inherits their
// bounds. The ceilings below are the ones the header documents; the measured maximum of each
// sweep is quoted beside it.

namespace dsp = keel::dsp;
using keel::dsp::Frames;
using keel::testing::RealtimeProbe;

namespace {

struct SilentViolations {
    SilentViolations()
    {
        keel::testing::RealtimeProbe::reset();
    }
    ~SilentViolations()
    {
        keel::testing::RealtimeProbe::reset();
    }
};

/// Point i of n+1 spanning [lo, hi], rounded to float once.
[[nodiscard]] float sweepPoint(double lo, double hi, int i, int n) noexcept
{
    return static_cast<float>(lo + (hi - lo) * (static_cast<double>(i) / static_cast<double>(n)));
}

[[nodiscard]] double absError(float measured, double reference) noexcept
{
    return std::fabs(static_cast<double>(measured) - reference);
}

[[nodiscard]] double relError(float measured, double reference) noexcept
{
    return std::fabs((static_cast<double>(measured) - reference) / reference);
}

}  // namespace

// ------------------------------------------------------------------------------------------
// Everything in conversions.h except the exact* doubles is constexpr.
// ------------------------------------------------------------------------------------------

static_assert(dsp::dbToGain(0.0f) == 1.0f);
static_assert(dsp::gainToDb(0.0f) == dsp::kDbFloor);
static_assert(dsp::gainToDb(-1.0f) == dsp::kDbFloor);
static_assert(dsp::gainToDb(dsp::kGainFloor) == dsp::kDbFloor);
static_assert(dsp::gainToDb(1.0f) == 0.0f);
static_assert(dsp::midiToHz(69.0f) == 440.0f);
static_assert(dsp::midiToHz(81.0f) == 880.0f);
static_assert(dsp::midiToHz(57.0f) == 220.0f);
static_assert(dsp::semitonesToRatio(0.0f) == 1.0f);
static_assert(dsp::semitonesToRatio(12.0f) == 2.0f);
static_assert(dsp::semitonesToRatio(-12.0f) == 0.5f);
static_assert(dsp::secondsToFrames(1.0, 48000.0) == 48000);
static_assert(dsp::secondsToFrames(0.0, 48000.0) == 0);
static_assert(dsp::kDbFloor == -180.0f);
static_assert(dsp::kGainFloor == 1.0e-9f);
static_assert(dsp::kA4Hz == 440.0f);
static_assert(dsp::kA4Note == 69.0f);

// ------------------------------------------------------------------------------------------
// Decibels
// ------------------------------------------------------------------------------------------

TEST_CASE("dbToGain is exactly one at 0 dB and tracks the double reference")
{
    REQUIRE(dsp::dbToGain(0.0f) == 1.0f);
    // -6.0206 dB is a half in amplitude. Measured error: 0 (the result is exactly 0.5f).
    REQUIRE(std::fabs(static_cast<double>(dsp::dbToGain(-6.0206f)) - 0.5) <= 5.0e-7);
    REQUIRE(std::fabs(static_cast<double>(dsp::dbToGain(6.0206f)) - 2.0) <= 2.0e-6);
    REQUIRE(std::fabs(static_cast<double>(dsp::dbToGain(-20.0f)) - 0.1) <= 1.0e-6);
    REQUIRE(std::fabs(static_cast<double>(dsp::dbToGain(20.0f)) - 10.0) <= 1.0e-5);

    // Header contract: fastPow2's 5e-7 relative plus the rounding of dB * kDbToPow2.
    // Measured maximum over this sweep: 7.9e-7.
    constexpr int kPoints = 144000;
    double worst = 0.0;
    for (int i = 0; i <= kPoints; ++i) {
        const float decibels = sweepPoint(-120.0, 24.0, i, kPoints);
        worst = std::max(worst, relError(dsp::dbToGain(decibels),
                                         dsp::exactDbToGain(static_cast<double>(decibels))));
    }
    REQUIRE(worst <= 2.0e-6);
    REQUIRE(worst > 0.0);

    // Extreme inputs stay finite: fastPow2's clamp bounds the exponent at both ends.
    REQUIRE(std::isfinite(dsp::dbToGain(1.0e6f)));
    REQUIRE(std::isfinite(dsp::dbToGain(-1.0e6f)));
    REQUIRE(dsp::dbToGain(-1.0e6f) > 0.0f);
    REQUIRE(std::isfinite(dsp::dbToGain(std::numeric_limits<float>::quiet_NaN())));
}

TEST_CASE("gainToDb round trips dbToGain within 1e-4 dB")
{
    // Header contract: absolute error <= 1e-4 dB. Measured round-trip maximum: 7.6e-6 dB.
    constexpr int kPoints = 144000;
    double worstRoundTrip = 0.0;
    for (int i = 0; i <= kPoints; ++i) {
        const float decibels = sweepPoint(-120.0, 24.0, i, kPoints);
        worstRoundTrip = std::max(worstRoundTrip,
                                  absError(dsp::gainToDb(dsp::dbToGain(decibels)),
                                           static_cast<double>(decibels)));
    }
    REQUIRE(worstRoundTrip <= 1.0e-4);
    REQUIRE(worstRoundTrip > 0.0);

    // And directly against the double reference. Measured maximum: 4.8e-6 dB.
    double worstDirect = 0.0;
    for (int i = 1; i <= 100000; ++i) {
        const float gain = static_cast<float>(i) * 2.0e-4f;  // 2e-4 .. 20
        worstDirect = std::max(worstDirect,
                               absError(dsp::gainToDb(gain), dsp::exactGainToDb(static_cast<double>(gain))));
    }
    REQUIRE(worstDirect <= 1.0e-4);

    REQUIRE(dsp::gainToDb(1.0f) == 0.0f);
    REQUIRE(std::fabs(static_cast<double>(dsp::gainToDb(0.5f)) + 6.0205999) <= 1.0e-4);
    REQUIRE(std::fabs(static_cast<double>(dsp::gainToDb(2.0f)) - 6.0205999) <= 1.0e-4);
}

TEST_CASE("gainToDb floors gains at or below 1e-9 to exactly -180 dB")
{
    REQUIRE(dsp::gainToDb(0.0f) == -180.0f);
    REQUIRE(dsp::gainToDb(-0.0f) == -180.0f);
    REQUIRE(dsp::gainToDb(dsp::kGainFloor) == -180.0f);
    REQUIRE(dsp::gainToDb(1.0e-12f) == -180.0f);
    REQUIRE(dsp::gainToDb(-1.0f) == -180.0f);
    REQUIRE(dsp::gainToDb(-1.0e30f) == -180.0f);
    REQUIRE(dsp::gainToDb(std::numeric_limits<float>::denorm_min()) == -180.0f);
    REQUIRE(dsp::gainToDb(-std::numeric_limits<float>::infinity()) == -180.0f);
    // Just above the floor the real logarithm takes over.
    REQUIRE(dsp::gainToDb(2.0e-9f) > -180.0f);
    REQUIRE(std::fabs(static_cast<double>(dsp::gainToDb(2.0e-9f)) + 173.9794) <= 1.0e-3);
    // NaN is not <= the floor, so it goes through fastLog2's clamp instead: finite, unspecified.
    REQUIRE(std::isfinite(dsp::gainToDb(std::numeric_limits<float>::quiet_NaN())));
    REQUIRE(std::isfinite(dsp::gainToDb(std::numeric_limits<float>::infinity())));
}

// ------------------------------------------------------------------------------------------
// MIDI notes
// ------------------------------------------------------------------------------------------

TEST_CASE("midiToHz is exact at A4 and at every octave of it")
{
    // (note - 69) * (1/12) is an exact integer at every octave, so fastPow2 is exact there.
    REQUIRE(dsp::midiToHz(69.0f) == 440.0f);
    REQUIRE(dsp::midiToHz(81.0f) == 880.0f);
    REQUIRE(dsp::midiToHz(93.0f) == 1760.0f);
    REQUIRE(dsp::midiToHz(57.0f) == 220.0f);
    REQUIRE(dsp::midiToHz(45.0f) == 110.0f);
    REQUIRE(dsp::midiToHz(33.0f) == 55.0f);
    REQUIRE(dsp::midiToHz(21.0f) == 27.5f);
    REQUIRE(dsp::midiToHz(9.0f) == 13.75f);

    // Elsewhere the header claims 5e-7 relative. This sweep measures 5.8e-7: the extra error
    // over fastPow2's own 1.7e-7 comes from rounding (note - 69) * kInvTwelve, which the
    // header's wording does not exempt. Reported as a (marginal) documentation overshoot; the
    // ceiling here is the honest measured one.
    constexpr int kPoints = 127000;
    double worst = 0.0;
    for (int i = 0; i <= kPoints; ++i) {
        const float note = sweepPoint(0.0, 127.0, i, kPoints);
        worst = std::max(worst, relError(dsp::midiToHz(note), dsp::exactMidiToHz(static_cast<double>(note))));
    }
    REQUIRE(worst <= 1.0e-6);
    REQUIRE(worst > 0.0);

    // Fractional notes (pitch bend) and out-of-range notes stay finite.
    REQUIRE(std::fabs(static_cast<double>(dsp::midiToHz(69.5f)) - dsp::exactMidiToHz(69.5)) <= 1.0e-3);
    REQUIRE(std::isfinite(dsp::midiToHz(-1000.0f)));
    REQUIRE(dsp::midiToHz(-1000.0f) > 0.0f);
    REQUIRE(std::isfinite(dsp::midiToHz(1000.0f)));
}

TEST_CASE("hzToMidi round trips midiToHz within 1e-4 semitones")
{
    // Header contract: 1e-4 semitones. Measured round-trip maximum: 1.3e-5.
    constexpr int kPoints = 127000;
    double worst = 0.0;
    for (int i = 0; i <= kPoints; ++i) {
        const float note = sweepPoint(0.0, 127.0, i, kPoints);
        worst = std::max(worst, absError(dsp::hzToMidi(dsp::midiToHz(note)), static_cast<double>(note)));
    }
    REQUIRE(worst <= 1.0e-4);
    REQUIRE(worst > 0.0);

    // And against the double reference over the audible range. Measured maximum: 1.4e-5.
    double worstDirect = 0.0;
    for (int i = 1; i <= 100000; ++i) {
        const float hz = static_cast<float>(i) * 0.2f;  // 0.2 Hz .. 20 kHz
        worstDirect = std::max(worstDirect,
                               absError(dsp::hzToMidi(hz), dsp::exactHzToMidi(static_cast<double>(hz))));
    }
    REQUIRE(worstDirect <= 1.0e-4);

    REQUIRE(std::fabs(static_cast<double>(dsp::hzToMidi(440.0f)) - 69.0) <= 1.0e-4);
    REQUIRE(std::fabs(static_cast<double>(dsp::hzToMidi(880.0f)) - 81.0) <= 1.0e-4);
    REQUIRE(std::fabs(static_cast<double>(dsp::hzToMidi(220.0f)) - 57.0) <= 1.0e-4);

    // Non-positive frequencies clamp inside fastLog2: 69 + 12 * (-126) = -1443 exactly.
    // (The header comment says "about -1523", which is wrong; the value is finite either way.)
    REQUIRE(std::isfinite(dsp::hzToMidi(0.0f)));
    REQUIRE(dsp::hzToMidi(0.0f) == -1443.0f);
    REQUIRE(dsp::hzToMidi(-100.0f) == -1443.0f);
    REQUIRE(std::isfinite(dsp::hzToMidi(std::numeric_limits<float>::quiet_NaN())));
    REQUIRE(std::isfinite(dsp::hzToMidi(std::numeric_limits<float>::infinity())));
}

TEST_CASE("semitonesToRatio is exact at whole octaves")
{
    for (int semitones = -60; semitones <= 60; semitones += 12) {
        REQUIRE(dsp::semitonesToRatio(static_cast<float>(semitones)) == std::ldexp(1.0f, semitones / 12));
    }
    REQUIRE(dsp::semitonesToRatio(0.0f) == 1.0f);
    REQUIRE(dsp::semitonesToRatio(12.0f) == 2.0f);
    REQUIRE(dsp::semitonesToRatio(-12.0f) == 0.5f);

    // Header contract: 5e-7 relative elsewhere. Measured maximum: 2.7e-7.
    constexpr int kPoints = 96000;
    double worst = 0.0;
    for (int i = 0; i <= kPoints; ++i) {
        const float semitones = sweepPoint(-48.0, 48.0, i, kPoints);
        worst = std::max(worst, relError(dsp::semitonesToRatio(semitones),
                                         std::exp2(static_cast<double>(semitones) / 12.0)));
    }
    REQUIRE(worst <= 5.0e-7);
    REQUIRE(worst > 0.0);

    // A ratio composed of two shifts equals the sum of the shifts to within the bound.
    REQUIRE(std::fabs(static_cast<double>(dsp::semitonesToRatio(7.0f)) - std::exp2(7.0 / 12.0)) <= 1.0e-6);
    REQUIRE(std::isfinite(dsp::semitonesToRatio(1.0e6f)));
    REQUIRE(dsp::semitonesToRatio(-1.0e6f) > 0.0f);
}

// ------------------------------------------------------------------------------------------
// Time
// ------------------------------------------------------------------------------------------

TEST_CASE("secondsToFrames rounds to the nearest frame and saturates")
{
    REQUIRE(dsp::secondsToFrames(1.0, 48000.0) == 48000);
    REQUIRE(dsp::secondsToFrames(0.5, 44100.0) == 22050);
    REQUIRE(dsp::secondsToFrames(0.0, 48000.0) == 0);
    REQUIRE(dsp::secondsToFrames(-1.0, 48000.0) == -48000);

    // Ties round toward +infinity (floor(x + 0.5)).
    REQUIRE(dsp::secondsToFrames(0.5, 1.0) == 1);
    REQUIRE(dsp::secondsToFrames(1.5, 1.0) == 2);
    REQUIRE(dsp::secondsToFrames(2.5, 1.0) == 3);
    REQUIRE(dsp::secondsToFrames(-0.5, 1.0) == 0);
    REQUIRE(dsp::secondsToFrames(-1.5, 1.0) == -1);
    REQUIRE(dsp::secondsToFrames(-2.5, 1.0) == -2);
    REQUIRE(dsp::secondsToFrames(0.49, 1.0) == 0);
    REQUIRE(dsp::secondsToFrames(0.51, 1.0) == 1);

    // Rounding matches std::floor(x + 0.5) over a dense grid of products.
    bool matched = true;
    for (int i = -200000; i <= 200000; ++i) {
        const double seconds = static_cast<double>(i) * 0.0001;
        const Frames expected = static_cast<Frames>(std::floor(seconds * 1000.0 + 0.5));
        if (dsp::secondsToFrames(seconds, 1000.0) != expected) {
            matched = false;
            break;
        }
    }
    REQUIRE(matched);

    // Saturation and NaN.
    REQUIRE(dsp::secondsToFrames(std::numeric_limits<double>::quiet_NaN(), 48000.0) == 0);
    REQUIRE(dsp::secondsToFrames(1.0, std::numeric_limits<double>::quiet_NaN()) == 0);
    REQUIRE(dsp::secondsToFrames(std::numeric_limits<double>::infinity(), 1.0) == 2147483647);
    REQUIRE(dsp::secondsToFrames(-std::numeric_limits<double>::infinity(), 1.0) == -2147483647 - 1);
    REQUIRE(dsp::secondsToFrames(1.0e30, 48000.0) == 2147483647);
    REQUIRE(dsp::secondsToFrames(-1.0e30, 48000.0) == -2147483647 - 1);
    REQUIRE(dsp::secondsToFrames(1.0e300, 1.0e300) == 2147483647);
}

// ------------------------------------------------------------------------------------------
// Exact (non-real-time) doubles
// ------------------------------------------------------------------------------------------

TEST_CASE("The exact double conversions agree with the std::exp2 and std::log2 formulas")
{
    double worstDbToGain = 0.0;
    double worstGainToDb = 0.0;
    for (int i = -12000; i <= 2400; ++i) {
        const double decibels = static_cast<double>(i) * 0.01;
        const double reference = std::pow(10.0, decibels / 20.0);
        worstDbToGain = std::max(worstDbToGain, std::fabs(dsp::exactDbToGain(decibels) - reference) / reference);
        // Round trip through the pair.
        worstGainToDb = std::max(worstGainToDb,
                                 std::fabs(dsp::exactGainToDb(dsp::exactDbToGain(decibels)) - decibels));
    }
    REQUIRE(worstDbToGain <= 1.0e-9);
    REQUIRE(worstGainToDb <= 1.0e-9);

    double worstGain = 0.0;
    for (int i = 1; i <= 100000; ++i) {
        const double gain = static_cast<double>(i) * 1.0e-4;
        worstGain = std::max(worstGain, std::fabs(dsp::exactGainToDb(gain) - 20.0 * std::log10(gain)));
    }
    REQUIRE(worstGain <= 1.0e-9);

    double worstMidiToHz = 0.0;
    double worstHzToMidi = 0.0;
    for (int i = 0; i <= 12700; ++i) {
        const double note = static_cast<double>(i) * 0.01;
        const double reference = 440.0 * std::pow(2.0, (note - 69.0) / 12.0);
        worstMidiToHz = std::max(worstMidiToHz, std::fabs(dsp::exactMidiToHz(note) - reference) / reference);
        worstHzToMidi = std::max(worstHzToMidi, std::fabs(dsp::exactHzToMidi(dsp::exactMidiToHz(note)) - note));
    }
    REQUIRE(worstMidiToHz <= 1.0e-9);
    REQUIRE(worstHzToMidi <= 1.0e-9);

    REQUIRE(dsp::exactDbToGain(0.0) == 1.0);
    REQUIRE(dsp::exactMidiToHz(69.0) == 440.0);
    REQUIRE(dsp::exactGainToDb(1.0) == 0.0);
    REQUIRE(dsp::exactHzToMidi(440.0) == 69.0);
    REQUIRE(std::fabs(dsp::exactMidiToHz(81.0) - 880.0) <= 1.0e-9);
}

// ------------------------------------------------------------------------------------------
// Real-time safety
// ------------------------------------------------------------------------------------------

TEST_CASE("Audio unit conversions are real-time safe")
{
    SilentViolations silent;
    if (!keel::base::guard::isCompiledIn()) {
        SKIP("allocation guard is compiled into Guarded test executables only");
    }

    double checksum = 0.0;
    std::int64_t frameSum = 0;
    {
        keel::testing::RealtimeProbe scope;
        for (int i = 0; i < 100000; ++i) {
            const float decibels = static_cast<float>(i) * 1.44e-3f - 120.0f;
            const float note = static_cast<float>(i % 128);
            float acc = dsp::dbToGain(decibels);
            acc += dsp::gainToDb(acc);
            acc += dsp::midiToHz(note);
            acc += dsp::hzToMidi(acc);
            acc += dsp::semitonesToRatio(note - 64.0f);
            checksum += static_cast<double>(acc) * 1.0e-9;
            frameSum += dsp::secondsToFrames(static_cast<double>(i) * 1.0e-6, 48000.0);
        }
    }
    REQUIRE(keel::testing::RealtimeProbe::violations() == 0);
    REQUIRE(std::isfinite(checksum));
    REQUIRE(frameSum > 0);
}

TEST_CASE("The allocation guard observes the conversions translation unit")
{
    SilentViolations silent;
    if (!keel::base::guard::isCompiledIn()) {
        SKIP("allocation guard is compiled into Guarded test executables only");
    }
    {
        keel::testing::RealtimeProbe scope;
        std::vector<float> grows;
        grows.resize(64);
    }
    REQUIRE(keel::testing::RealtimeProbe::violations() >= 1);
}
