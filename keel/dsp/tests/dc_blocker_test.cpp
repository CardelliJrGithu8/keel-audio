// Contract under test: filters.hpp's DcBlocker - its corner, in hertz, at 44.1, 48 and 96 kHz, and a
// corner changed mid-signal with the filter's history kept. Both come from the DSP library's mutation run
// OR-009 (2026-10-06, its properties P3 and P5): a configure() that computed the pole at a fixed 48 kHz
// and one that also cleared the output state each passed every keel/dsp suite.

#include <keel/dsp/filters.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <numbers>

using namespace keel;

namespace {

/// The amplitude of a sine at `hz` after the blocker, relative to the sine's: one DFT bin over whole
/// cycles, taken after ten time constants of the corner, from a reset blocker. `hz` divides `rate`.
[[nodiscard]] double gainAt(dsp::DcBlocker& blocker, double hz, double rate) {
    const auto cycle = static_cast<std::uint64_t>(rate / hz);
    const auto settle = static_cast<std::uint64_t>(std::ceil(10.0 / (2.0 * std::numbers::pi * hz) * rate));
    const std::uint64_t start = (settle / cycle + 1) * cycle;
    const std::uint64_t end = start + 4 * cycle;
    blocker.reset();
    double inRe = 0.0;
    double inIm = 0.0;
    double outRe = 0.0;
    double outIm = 0.0;
    for (std::uint64_t n = 0; n < end; ++n) {
        const double phase = 2.0 * std::numbers::pi * static_cast<double>(n % cycle) / static_cast<double>(cycle);
        const auto x = static_cast<float>(std::sin(phase));
        const float y = blocker.tick(x);
        if (n >= start) {
            inRe += static_cast<double>(x) * std::cos(phase);
            inIm += static_cast<double>(x) * std::sin(phase);
            outRe += static_cast<double>(y) * std::cos(phase);
            outIm += static_cast<double>(y) * std::sin(phase);
        }
    }
    return std::hypot(outRe, outIm) / std::hypot(inRe, inIm);
}

} // namespace

KEEL_TEST(dsp_dc_blocker_is_three_db_down_at_its_corner_at_every_rate) {
    // |H| at the configured corner is 1/sqrt(2) while the corner is well below the rate: the exact response
    // of this pole, (2 - 2 cos w) / (1 - 2R cos w + R^2) with R = exp(-w), is within 0.7 % of it at 100 Hz
    // at all three rates, and the check allows 1 %. A pole computed at 48 kHz reads 4.1 % high at 44.1 kHz
    // and 37 % low at 96 kHz.
    const double half = 1.0 / std::numbers::sqrt2;
    std::uint32_t failures = 0;
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        for (const double hz : {5.0, 20.0, 100.0}) {
            dsp::DcBlocker blocker;
            blocker.configure(static_cast<float>(hz), rate);
            const double gain = gainAt(blocker, hz, rate);
            const bool ok = std::fabs(gain - half) <= 0.01 * half;
            failures += ok ? 0u : 1u;
            std::printf("    %5.0f Hz rate, corner %5.1f Hz: |H| there %.5f (%+.2f %% from 1/sqrt 2)%s\n", rate, hz, gain,
                        100.0 * (gain - half) / half, ok ? "" : "  <- FAILS");
        }
    }
    KEEL_CHECK_EQ(failures, 0u);
}

KEEL_TEST(dsp_dc_blocker_default_corner_is_ten_hertz_at_every_rate) {
    // configure(sampleRate), the one-argument form, puts the corner at kDefaultDcBlockerHz at every rate: 3 dB
    // down at 10 Hz to within 1 % (the exact response of this pole there is 0.02 % off 1/sqrt 2). The cross-
    // rate rule of docs/TESTING.md: a corner computed from a rate fixed at 48 kHz reads 4 % high at 44.1 kHz.
    const double half = 1.0 / std::numbers::sqrt2;
    std::uint32_t failures = 0;
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        dsp::DcBlocker blocker;
        blocker.configure(rate);
        const double gain = gainAt(blocker, static_cast<double>(dsp::kDefaultDcBlockerHz), rate);
        const bool ok = std::fabs(gain - half) <= 0.01 * half;
        failures += ok ? 0u : 1u;
        std::printf("    %5.0f Hz: |H| at %.0f Hz %.5f (%+.2f %% from 1/sqrt 2)%s\n", rate,
                    static_cast<double>(dsp::kDefaultDcBlockerHz), gain, 100.0 * (gain - half) / half, ok ? "" : "  <- FAILS");
    }
    KEEL_CHECK_EQ(failures, 0u);
}

KEEL_TEST(dsp_dc_blocker_changes_its_corner_and_nothing_else) {
    // configure() moves the pole and keeps the history, as filters.hpp says ("the corner frequency is kept"
    // by reset(); configure() keeps the states). Mid-signal - a 200 Hz sine at half scale over an offset of
    // 0.25, a second in - moving the corner from 5 Hz to 200 Hz leaves inputState() and outputState() exactly
    // as they were, changes pole() to exp(-2 pi 200 / rate), and the next output is that pole's recurrence
    // from the kept states. (The DSP library's first form of this, the step at the change against the
    // render's own steepest step, fails on this very filter at these corners: 4.3 times, at 20 Hz.)
    std::uint32_t failures = 0;
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        dsp::DcBlocker blocker;
        blocker.configure(5.0f, rate);
        const auto input = [rate](std::uint64_t n) {
            return static_cast<float>(0.25 + 0.5 * std::sin(2.0 * std::numbers::pi * 200.0 * static_cast<double>(n) / rate));
        };
        const auto change = static_cast<std::uint64_t>(rate);
        for (std::uint64_t n = 0; n < change; ++n) {
            static_cast<void>(blocker.tick(input(n)));
        }
        const float inputState = blocker.inputState();
        const float outputState = blocker.outputState();
        blocker.configure(200.0f, rate);
        const bool kept = blocker.inputState() == inputState && blocker.outputState() == outputState;
        const auto pole = static_cast<float>(std::exp(-2.0 * std::numbers::pi * 200.0 / rate));
        const float x = input(change);
        const float next = blocker.tick(x);
        const float expected = (x + dsp::kAntiDenormal) - inputState + pole * outputState;
        const bool ok = kept && blocker.pole() == pole && next == expected && outputState != 0.0f;
        failures += ok ? 0u : 1u;
        std::printf("    %5.0f Hz: states %.6g and %.6g %s; pole %.9g (expected %.9g); next output %.9g (expected %.9g)%s\n",
                    rate, static_cast<double>(inputState), static_cast<double>(outputState), kept ? "kept" : "CHANGED",
                    static_cast<double>(blocker.pole()), static_cast<double>(pole), static_cast<double>(next),
                    static_cast<double>(expected), ok ? "" : "  <- FAILS");
    }
    KEEL_CHECK_EQ(failures, 0u);
}
