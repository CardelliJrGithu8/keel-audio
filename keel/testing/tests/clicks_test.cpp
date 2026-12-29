// The measurement kit's click instruments (the DSP roadmap's E2, docs/TESTING.md "Measurement kit"): the level gate
// for periodic artefacts (levelgate.hpp) and the switch measure (switchclick.hpp), each against renders whose defect is
// known by construction, each with the fault it exists to catch and the clean case it must pass.

#include <keel/testing/measure/levelgate.hpp>
#include <keel/testing/measure/switchclick.hpp>
#include <keel/testing/test.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <numbers>
#include <span>
#include <utility>
#include <vector>

using namespace keel::testing::measure;

namespace {

constexpr double kRate = 48000.0;
constexpr double kTwoPi = 2.0 * std::numbers::pi;
constexpr double kMinus18 = 0.12589254117941673; // -18 dBFS
constexpr std::size_t kHalfSecond = 14400;       // 50 ms, a 200 ms ramp, 50 ms (at 48 kHz: the DSP library's ramp)
constexpr std::size_t kRampBegin = 2400;
constexpr std::size_t kRampFrames = 9600;

/// A deterministic value in [-1, 1) for index i (the kit's tests do not depend on keel/dsp).
[[nodiscard]] double scramble(std::uint64_t i) {
    std::uint64_t x = (i + 1) * 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    x ^= x >> 31;
    return static_cast<double>(x >> 11) * 0x1p-52 - 1.0;
}

/// Where the ramp is at frame i: 0 before it, 1 after, linear between. `period` > 1 reads it once per period frames.
[[nodiscard]] double rampAt(std::size_t i, std::size_t period) {
    const std::size_t at = period > 1 ? i - i % period : i;
    const double x = (static_cast<double>(at) - static_cast<double>(kRampBegin)) / static_cast<double>(kRampFrames);
    return std::fmin(1.0, std::fmax(0.0, x));
}

using Tone = std::pair<double, double>; // hz, amplitude

/// Partials through a gain from `from` to `to` along the ramp, read every `period` frames, plus `material` added after
/// the gain, where the control does not reach.
[[nodiscard]] std::vector<float> gained(std::span<const Tone> partials, double from, double to, std::size_t period,
                                        std::span<const float> material = {}) {
    std::vector<float> out(kHalfSecond);
    for (std::size_t i = 0; i < out.size(); ++i) {
        const double gain = from + (to - from) * rampAt(i, period);
        double sum = 0.0;
        double phase = 0.3;
        for (const auto& [hz, amplitude] : partials) {
            sum += amplitude * std::sin(kTwoPi * hz * static_cast<double>(i) / kRate + phase);
            phase += 1.1;
        }
        out[i] = static_cast<float>(gain * sum + (material.empty() ? 0.0 : static_cast<double>(material[i])));
    }
    return out;
}

constexpr Tone kThree[] = {{220.0, kMinus18}, {997.0, kMinus18}, {3163.0, kMinus18}};

void printGate(const char* what, const LevelGateReport& report) {
    std::printf("    %s, P = %.0f: %zu windows, %zu bands, %zu failing, %zu on moving material; worst S %.1f dB (M %.1f "
                "dB, %.1f dBFS, partial %zu, k %zu %s, %.0f-%.0f Hz)%s\n",
                what, report.periodFrames, report.windows, report.bands, report.failingBands, report.movingBands,
                report.worst.sDb, report.worst.mDb, report.worst.dbfs, report.worst.partial, report.worst.image,
                report.worst.upper ? "above" : "below", report.worst.loHz, report.worst.hiHz,
                report.fails ? ": FAILS" : "");
}

} // namespace

// The gain of three partials ramps from 0.1 to 1 over 200 ms, read per frame and read once per 32-frame tick: the
// tick's staircase leaves images 46 dB under the partials at the bottom of the ramp, which DL-009's gate fails, and the
// per-frame ramp leaves nothing above the window's own leakage. Floors: the same partials with the gain held at each end.
KEEL_TEST(testing_measure_level_gate_fails_a_staircase_and_passes_a_ramp) {
    const std::vector<float> ramp = gained(kThree, 0.1, 1.0, 1);
    const std::vector<float> stair = gained(kThree, 0.1, 1.0, 32);
    const std::vector<float> low = gained(kThree, 0.1, 0.1, 1);
    const std::vector<float> high = gained(kThree, 1.0, 1.0, 1);
    const std::span<const float> floors[] = {low, high};
    const DeclaredPartial partials[] = {{0, kHalfSecond, 220.0, {}, {1}}, {0, kHalfSecond, 997.0, {}, {1}},
                                        {0, kHalfSecond, 3163.0, {}, {1}}};
    const double periods[] = {32.0, 37.0};
    const Region region{kRampBegin, kRampBegin + kRampFrames};
    const std::vector<LevelGateReport> smooth = levelGate(ramp, floors, {}, region, partials, periods);
    const std::vector<LevelGateReport> stepped = levelGate(stair, floors, {}, region, partials, periods);
    printGate("per-frame ramp", smooth[0]);
    printGate("per-frame ramp", smooth[1]);
    printGate("once per tick", stepped[0]);
    printGate("once per tick", stepped[1]);
    KEEL_REQUIRE(stepped[0].applicable);
    KEEL_CHECK(stepped[0].fails);
    KEEL_CHECK(stepped[0].worst.sDb > -50.0);
    KEEL_CHECK(stepped[0].failingBands > 0u);
    KEEL_CHECK_EQ(smooth[0].failingBands, 0u);
    KEEL_CHECK_FALSE(smooth[0].fails);
    KEEL_CHECK_FALSE(smooth[1].fails);
    KEEL_CHECK(smooth[0].worst.sDb < -80.0);
    KEEL_CHECK(smooth[1].worst.sDb < -80.0);

    // No floor: the artefact is the band's whole energy, so M is 0 dB and S at least what the floors leave.
    const LevelGateReport bare = levelGate(stair, {}, {}, region, partials, 32.0);
    KEEL_CHECK_NEAR(bare.worst.mDb, 0.0, 1e-9);
    KEEL_CHECK(bare.worst.sDb >= stepped[0].worst.sDb - 1e-9);

    // Nothing declared, nothing measured.
    KEEL_CHECK_FALSE(levelGate(stair, floors, {}, region, {}, 32.0).applicable);
}

// A level ramp from silence. A ripple of 7e-5 on the level - near what host points every 37 frames leave after Keel's
// 20 ms smoother, which conformance's fixture measured at -109 dBFS - reads high against a carrier the bottom of the
// ramp makes nearly silent, but sits under -100 dBFS, and passes; the same ramp read once per 32-frame tick reaches
// above it, and fails. The floor is absolute: a floor relative to the render's loudest moment made a verdict depend on
// what else the script played.
KEEL_TEST(testing_measure_level_gate_judges_a_ramp_from_silence_against_full_scale) {
    const auto render = [](bool perTick, double held) {
        std::vector<float> out(kHalfSecond);
        for (std::size_t i = 0; i < out.size(); ++i) {
            double level = held >= 0.0 ? held : rampAt(i, perTick ? 32 : 1);
            if (held < 0.0 && !perTick && level > 0.0) {
                level = std::fmax(0.0, level + 7e-5 * std::sin(kTwoPi * 1297.3 * static_cast<double>(i) / kRate));
            }
            double sum = 0.0;
            double phase = 0.3;
            for (const auto& [hz, amplitude] : kThree) {
                sum += amplitude * std::sin(kTwoPi * hz * static_cast<double>(i) / kRate + phase);
                phase += 1.1;
            }
            out[i] = static_cast<float>(level * sum);
        }
        return out;
    };
    std::vector<std::vector<float>> held;
    for (const double v : {0.0, 0.25, 0.5, 0.75, 1.0}) {
        held.push_back(render(false, v));
    }
    const std::span<const float> floors[] = {held[0], held[1], held[2], held[3], held[4]};
    std::vector<double> where(kHalfSecond);
    for (std::size_t i = 0; i < where.size(); ++i) {
        where[i] = 4.0 * rampAt(i, 1);
    }
    const DeclaredPartial partials[] = {{0, kHalfSecond, 220.0, {}, {1}}, {0, kHalfSecond, 997.0, {}, {1}},
                                        {0, kHalfSecond, 3163.0, {}, {1}}};
    const Region region{kRampBegin, kRampBegin + kRampFrames};
    const double periods[] = {32.0, 37.0};
    const std::vector<LevelGateReport> ripple = levelGate(render(false, -1.0), floors, where, region, partials, periods);
    const std::vector<LevelGateReport> stair = levelGate(render(true, -1.0), floors, where, region, partials, periods);
    printGate("ripple of 7e-5", ripple[1]);
    printGate("once per tick", stair[0]);
    std::printf("    once per tick, the worst failing band: S %.1f dB at %.1f dBFS\n", stair[0].worstFailing.sDb,
                stair[0].worstFailing.dbfs);
    KEEL_CHECK_FALSE(ripple[0].fails);
    KEEL_CHECK_FALSE(ripple[1].fails);
    KEEL_CHECK(ripple[1].worst.sDb >= -60.0); // high against its own carrier at the bottom of the ramp ...
    KEEL_CHECK(ripple[1].worst.dbfs < -100.0); // ... and under the absolute floor
    KEEL_CHECK(stair[0].fails);
    KEEL_CHECK(stair[0].worstFailing.dbfs >= -100.0);
}

// Which period: a 32-frame staircase read at P = 32 and P = 37 fails both, since their images lie within the 10 ms
// window's main lobe of each other. Measured again with a 50 ms window and only the bands no other period shares, the
// staircase fails P = 32's exclusive bands and none of P = 37's (the DSP library's second pass). The long window alone
// is not enough: a few of P = 37's images still lie within its main lobe of a 32-frame image and fail with it, which
// is what the rule takes out.
KEEL_TEST(testing_measure_level_gate_names_the_period_a_staircase_is_on) {
    const std::vector<float> stair = gained(kThree, 0.1, 1.0, 32);
    const std::vector<float> low = gained(kThree, 0.1, 0.1, 1);
    const std::vector<float> high = gained(kThree, 1.0, 1.0, 1);
    const std::span<const float> floors[] = {low, high};
    const DeclaredPartial partials[] = {{0, kHalfSecond, 220.0, {}, {1}}, {0, kHalfSecond, 997.0, {}, {1}},
                                        {0, kHalfSecond, 3163.0, {}, {1}}};
    const double periods[] = {32.0, 37.0};
    const Region region{kRampBegin, kRampBegin + kRampFrames};
    LevelGateOptions naming;
    naming.windowSeconds = 0.050;
    naming.hopSeconds = 0.010;
    naming.zeroPad = 4;
    const LevelGateOptions longWindow = naming;
    naming.exclusiveBands = true;
    const std::vector<LevelGateReport> first = levelGate(stair, floors, {}, region, partials, periods);
    const std::vector<LevelGateReport> every = levelGate(stair, floors, {}, region, partials, periods, longWindow);
    const std::vector<LevelGateReport> second = levelGate(stair, floors, {}, region, partials, periods, naming);
    printGate("10 ms, every band", first[0]);
    printGate("10 ms, every band", first[1]);
    printGate("50 ms, every band", every[0]);
    printGate("50 ms, every band", every[1]);
    printGate("50 ms, exclusive bands", second[0]);
    printGate("50 ms, exclusive bands", second[1]);
    KEEL_REQUIRE(first[0].fails && first[1].fails);
    KEEL_REQUIRE(second[0].applicable && second[1].applicable);
    KEEL_CHECK(second[0].failingBands > 2 * second[1].failingBands);
    // A band no 32-frame image shares holds none of a 32-frame staircase, so P = 37's exclusive bands are clean ...
    KEEL_CHECK_EQ(second[1].failingBands, std::size_t{0});
    // ... and the rule is what makes them so: without it the long window still fails some of P = 37's bands.
    KEEL_CHECK(every[1].failingBands > 0u);
}

// An instrument's partials: a harmonic series on 220 Hz to the 8th, falling as 1 / h, 2.2 window bins apart. Each
// harmonic gets a cell of its own, so the staircase is still found against the right carrier and the ramp still passes.
// A series on 110 Hz, of which a 10 ms window holds 1.1 periods, is not measured at all (DL-009's validity rule).
KEEL_TEST(testing_measure_level_gate_measures_a_dense_harmonic_series) {
    const auto series = [](double f0, std::size_t period, double held) {
        std::vector<float> out(kHalfSecond);
        for (std::size_t i = 0; i < out.size(); ++i) {
            const double gain = held >= 0.0 ? held : 0.1 + 0.9 * rampAt(i, period);
            double sum = 0.0;
            for (int h = 1; h <= 8; ++h) {
                sum += 0.2 / h * std::sin(kTwoPi * f0 * h * static_cast<double>(i) / kRate + 0.37 * h);
            }
            out[i] = static_cast<float>(gain * sum);
        }
        return out;
    };
    const std::vector<float> low = series(220.0, 1, 0.1);
    const std::vector<float> high = series(220.0, 1, 1.0);
    const std::span<const float> floors[] = {low, high};
    const DeclaredPartial note[] = {{0, kHalfSecond, 220.0, {}, {1, 2, 3, 4, 5, 6, 7, 8}}};
    const Region region{kRampBegin, kRampBegin + kRampFrames};
    const LevelGateReport ramp = levelGate(series(220.0, 1, -1.0), floors, {}, region, note, 32.0);
    const LevelGateReport stair = levelGate(series(220.0, 32, -1.0), floors, {}, region, note, 32.0);
    printGate("a series on 220 Hz, per-frame ramp", ramp);
    printGate("a series on 220 Hz, once per tick", stair);
    KEEL_REQUIRE(stair.applicable);
    KEEL_CHECK(stair.fails);
    KEEL_CHECK_FALSE(ramp.fails);
    const DeclaredPartial lowNote[] = {{0, kHalfSecond, 110.0, {}, {1, 2, 3, 4, 5, 6, 7, 8}}};
    KEEL_CHECK_FALSE(levelGate(series(110.0, 32, -1.0), {}, {}, region, lowNote, 32.0).applicable);
}

// The same staircase under noise the control does not touch, 30 dB above the artefact in its bands: the difference
// from the floors takes the noise out, so S stays the artefact's, and M says it is buried - the gate passes. Subtracting
// POWERS instead would have read the cross term between the noise and the artefact as artefact.
KEEL_TEST(testing_measure_level_gate_lets_material_the_control_leaves_alone_bury_an_artefact) {
    std::vector<float> noise(kHalfSecond);
    for (std::size_t i = 0; i < noise.size(); ++i) {
        noise[i] = static_cast<float>(0.17 * scramble(i));
    }
    const std::vector<float> clean = gained(kThree, 0.1, 1.0, 32);
    const std::vector<float> stair = gained(kThree, 0.1, 1.0, 32, noise);
    const std::vector<float> low = gained(kThree, 0.1, 0.1, 1, noise);
    const std::vector<float> high = gained(kThree, 1.0, 1.0, 1, noise);
    const std::vector<float> lowClean = gained(kThree, 0.1, 0.1, 1);
    const std::vector<float> highClean = gained(kThree, 1.0, 1.0, 1);
    const std::span<const float> floors[] = {low, high};
    const std::span<const float> cleanFloors[] = {lowClean, highClean};
    const DeclaredPartial partials[] = {{0, kHalfSecond, 220.0, {}, {1}}, {0, kHalfSecond, 997.0, {}, {1}},
                                        {0, kHalfSecond, 3163.0, {}, {1}}};
    const Region region{kRampBegin, kRampBegin + kRampFrames};
    const LevelGateReport alone = levelGate(clean, cleanFloors, {}, region, partials, 32.0);
    const LevelGateReport buried = levelGate(stair, floors, {}, region, partials, 32.0);
    printGate("alone", alone);
    printGate("under noise", buried);
    std::printf("    under noise, the largest S with M >= -20 dB: %.1f dB%s\n", buried.worstVisible.sDb,
                buried.worstVisible.measured ? "" : " (no band reaches M = -20 dB)");
    KEEL_REQUIRE(alone.fails);
    KEEL_CHECK_FALSE(buried.fails);
    KEEL_CHECK(buried.worst.sDb <= alone.worst.sDb + 0.5);
    KEEL_CHECK(buried.worst.sDb >= alone.worst.sDb - 6.0);
    KEEL_CHECK(buried.worst.mDb < -20.0);
}

// Two partials, the second an octave above the first and 40 dB under it, through one staircase gain: at P = 32 every
// image of the second lands on an image of the first (2000 - 1500 = 1500 - 1000, and so on up), so measured against the
// weaker partial each would read 40 dB high. Each is the stronger partial's, and the worst S is the first partial's alone.
KEEL_TEST(testing_measure_level_gate_gives_a_shared_band_to_the_stronger_partial) {
    constexpr Tone kFirst[] = {{1000.0, kMinus18}};
    constexpr Tone kBoth[] = {{1000.0, kMinus18}, {2000.0, kMinus18 * 0.01}};
    const std::vector<float> one = gained(kFirst, 0.1, 1.0, 32);
    const std::vector<float> two = gained(kBoth, 0.1, 1.0, 32);
    const DeclaredPartial first[] = {{0, kHalfSecond, 1000.0, {}, {1}}};
    const DeclaredPartial both[] = {{0, kHalfSecond, 1000.0, {}, {1}}, {0, kHalfSecond, 2000.0, {}, {1}}};
    const Region region{kRampBegin, kRampBegin + kRampFrames};
    const LevelGateReport alone = levelGate(one, {}, {}, region, first, 32.0);
    const LevelGateReport shared = levelGate(two, {}, {}, region, both, 32.0);
    printGate("first alone", alone);
    printGate("both", shared);
    KEEL_REQUIRE(alone.applicable && shared.applicable);
    KEEL_CHECK_NEAR(shared.worst.sDb, alone.worst.sDb, 1.0);
    KEEL_CHECK(shared.worst.partial == 0u);

    // The lower images fold at 0 Hz: |c - f| for c below f.
    static_assert(detail::lowerImage(1500.0, 3000.0, 3300.0) == std::pair<double, double>{1500.0, 1800.0});
    static_assert(detail::lowerImage(1500.0, 200.0, 300.0) == std::pair<double, double>{1200.0, 1300.0});
    static_assert(detail::lowerImage(1500.0, 1400.0, 1700.0) == std::pair<double, double>{0.0, 200.0});
    ctx.pass();
}

// Material that follows the control - a product of a saturator's drive, here a tone in a sideband band whose level
// rises with the control, per frame and with no staircase anywhere - is legitimate, and sits between the floors that
// bracket the control. Told where the control is, the gate passes it; told the control never left the first floor, the
// product's rise reads as an artefact and fails, which is what `floorAt` is for.
KEEL_TEST(testing_measure_level_gate_judges_material_that_follows_the_control_against_its_neighbours) {
    constexpr double kProductHz = 2497.0; // 1500 + 997: the first image above the partial at P = 32
    const auto render = [](double held) {
        std::vector<float> out(kHalfSecond);
        for (std::size_t i = 0; i < out.size(); ++i) {
            const double v = held >= 0.0 ? held : rampAt(i, 1);
            const double t = static_cast<double>(i) / kRate;
            out[i] = static_cast<float>(kMinus18 * std::sin(kTwoPi * 997.0 * t + 0.3) +
                                        (0.01 + 0.05 * v) * std::sin(kTwoPi * kProductHz * t + 1.4));
        }
        return out;
    };
    const std::vector<float> moving = render(-1.0);
    std::vector<std::vector<float>> held;
    for (const double v : {0.0, 0.25, 0.5, 0.75, 1.0}) {
        held.push_back(render(v));
    }
    const std::span<const float> floors[] = {held[0], held[1], held[2], held[3], held[4]};
    std::vector<double> where(kHalfSecond);
    std::vector<double> nowhere(kHalfSecond, 0.0);
    for (std::size_t i = 0; i < where.size(); ++i) {
        where[i] = 4.0 * rampAt(i, 1);
    }
    const DeclaredPartial partial[] = {{0, kHalfSecond, 997.0, {}, {1}}};
    const Region region{kRampBegin, kRampBegin + kRampFrames};
    const LevelGateReport told = levelGate(moving, floors, where, region, partial, 32.0);
    const LevelGateReport every = levelGate(moving, floors, {}, region, partial, 32.0);
    const LevelGateReport wrong = levelGate(moving, floors, nowhere, region, partial, 32.0);
    printGate("floors around the control", told);
    printGate("every floor", every);
    printGate("the first floor only", wrong);
    KEEL_CHECK_FALSE(told.fails);
    KEEL_CHECK_FALSE(every.fails);
    KEEL_CHECK(wrong.fails);
}

namespace {

constexpr double kPartials[] = {220.0, 997.0, 3163.0};

/// A's threshold for kPartials at 48 kHz, calibrated once for the suite: 384 switches, most of the suite's time.
[[nodiscard]] double threshold48k() {
    static const double threshold = calibratedSwitchThresholdDb(kPartials, SwitchOptions{});
    return threshold;
}

void printSwitch(const char* what, const SwitchReport& report) {
    std::printf("    %s: C %.1f dB, M %.1f dB, A %.1f dB (threshold %.1f dB), the change %.1f dB, %zu step(s) on the tick "
                "grid%s%s\n",
                what, report.cDb, report.mDb, report.aDb, report.thresholdADb, report.changeDb, report.steps,
                report.stepped ? ", STEPPED" : "", report.fails ? ": FAILS" : "");
}

/// The three partials at gains `before` and then `after` from frame `at` on, plus `material` (hz, amplitude) throughout.
[[nodiscard]] std::vector<float> switched(std::size_t n, std::size_t at, double before, double after,
                                          std::span<const Tone> material = {}) {
    std::vector<float> out(n);
    for (std::size_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) / kRate;
        const double gain = i < at ? before : after;
        double sum = 0.0;
        double phase = 0.3;
        for (const double hz : kPartials) {
            sum += gain * kMinus18 * std::sin(kTwoPi * hz * t + phase);
            phase += 1.1;
        }
        for (const auto& [hz, amplitude] : material) {
            sum += amplitude * std::sin(kTwoPi * hz * t + phase);
            phase += 0.7;
        }
        out[i] = static_cast<float>(sum);
    }
    return out;
}

} // namespace

// Calibrated on seeds 0 to 127 (clean switches: a raised cosine, a linear ramp and a one-pole to 99 %, each over
// 5 ms), scored on 64 seeds from 1000. No clean switch fails; an instant switch fails unless it lands where the two
// states nearly coincide (4 in 512 on the oracle's run, see calibratedSwitchThresholdDb); a crossfade stepped once per
// 32-frame tick is named as stepped; a 1 ms raised cosine, between the two, is printed and not judged.
KEEL_TEST(testing_measure_switch_click_tells_an_instant_switch_from_a_clean_one) {
    constexpr int kSeeds = 64;
    const SwitchOptions options;
    const double threshold = threshold48k();
    std::printf("    A's threshold for 220, 997 and 3163 Hz at 48 kHz, from 384 clean switches: %.1f dB\n", threshold);
    struct Row {
        const char* name;
        SwitchShape shape;
        double seconds;
    };
    const Row rows[] = {
        {"instant", SwitchShape::Instant, 0.0},
        {"raised cosine, 5 ms", SwitchShape::RaisedCosine, 0.005},
        {"linear, 5 ms", SwitchShape::Linear, 0.005},
        {"one-pole to 99 % in 5 ms", SwitchShape::OnePole99, 0.005},
        {"raised cosine, 20 ms", SwitchShape::RaisedCosine, 0.020},
        {"one-pole to 99 % in 20 ms", SwitchShape::OnePole99, 0.020},
        {"raised cosine, 5 ms, held per 32-frame tick", SwitchShape::SteppedRaisedCosine, 0.005},
        {"raised cosine, 1 ms", SwitchShape::RaisedCosine, 0.001},
    };
    for (const Row& row : rows) {
        double lowest = 300.0;
        double highest = -300.0;
        int failed = 0;
        int stepped = 0;
        for (std::uint64_t seed = 1000; seed < 1000 + kSeeds; ++seed) {
            const SyntheticSwitch s = syntheticSwitch(kPartials, row.shape, row.seconds, seed, options);
            const SwitchReport report = switchClick(s.render, s.switchFrame, kPartials, threshold, options);
            KEEL_REQUIRE(report.applicable);
            lowest = std::fmin(lowest, report.aDb);
            highest = std::fmax(highest, report.aDb);
            failed += report.fails ? 1 : 0;
            stepped += report.stepped ? 1 : 0;
        }
        std::printf("    %-46s A %6.1f .. %6.1f dB, %d of %d fail, %d stepped\n", row.name, lowest, highest, failed, kSeeds,
                    stepped);
        switch (row.shape) {
        case SwitchShape::Instant:
            KEEL_CHECK(failed >= kSeeds - 2);
            KEEL_CHECK(stepped == 0);
            break;
        case SwitchShape::SteppedRaisedCosine: KEEL_CHECK(stepped == kSeeds); break;
        default:
            if (row.seconds >= 0.005) {
                KEEL_CHECK(failed == 0);
                KEEL_CHECK(stepped == 0);
            }
            break;
        }
    }
}

// Content above fs / 4, where the stepped detector listens, is not steps: partials at 13 and 17.3 kHz put steady energy
// there, which the quiet span's bursts hold as background, so neither an instant switch nor a clean one is called
// stepped (the DSP library asked for a bright fixture to stay in the suite). Whether a crossfade stepped per tick is
// still named on such content is printed, not judged: its bursts must clear ten times what the partials put there.
KEEL_TEST(testing_measure_switch_click_does_not_call_bright_content_stepped) {
    constexpr double kBright[] = {13000.0, 17300.0};
    const SwitchOptions options;
    const double threshold = calibratedSwitchThresholdDb(kBright, options);
    struct Row {
        const char* name;
        SwitchShape shape;
    };
    const Row rows[] = {{"instant", SwitchShape::Instant},
                        {"raised cosine, 5 ms", SwitchShape::RaisedCosine},
                        {"one-pole to 99 % in 5 ms", SwitchShape::OnePole99},
                        {"raised cosine, 5 ms, held per tick", SwitchShape::SteppedRaisedCosine}};
    for (const Row& row : rows) {
        int stepped = 0;
        int failed = 0;
        for (std::uint64_t seed = 300; seed < 308; ++seed) {
            const SyntheticSwitch s = syntheticSwitch(kBright, row.shape, 0.005, seed, options);
            const SwitchReport report = switchClick(s.render, s.switchFrame, kBright, threshold, options);
            KEEL_REQUIRE(report.applicable);
            stepped += report.stepped ? 1 : 0;
            failed += report.fails ? 1 : 0;
        }
        std::printf("    13 and 17.3 kHz, %-36s %d of 8 stepped, %d of 8 fail (A's threshold %.1f dB)\n", row.name,
                    stepped, failed, threshold);
        if (row.shape != SwitchShape::SteppedRaisedCosine) {
            KEEL_CHECK_EQ(stepped, 0);
        }
    }
}

// Abrupt is not enough, and neither is loud. An instant switch that changes the partials by a ten-thousandth of
// themselves is as abrupt as any and 80 dB under them, so C passes it; one that changes them by a tenth is 20 dB
// quieter than a full change and just as abrupt, so A fails it where C alone would have read a smaller click; a render
// that does not change at all passes everything.
KEEL_TEST(testing_measure_switch_click_passes_what_changes_too_little_to_hear) {
    const SwitchOptions options;
    const double threshold = threshold48k();
    const std::size_t n = 2 * 2400 + 960 + 960;
    const std::size_t at = 2400 + 480;
    const SwitchReport loud = switchClick(switched(n, at, 1.0, 0.5), at, kPartials, threshold, options);
    const SwitchReport tenth = switchClick(switched(n, at, 1.0, 0.9), at, kPartials, threshold, options);
    const SwitchReport tiny = switchClick(switched(n, at, 1.0, 1.0001), at, kPartials, threshold, options);
    const SwitchReport none = switchClick(switched(n, at, 1.0, 1.0), at, kPartials, threshold, options);
    printSwitch("instant, to half", loud);
    printSwitch("instant, by a tenth", tenth);
    printSwitch("instant, by 1e-4", tiny);
    printSwitch("no change", none);
    KEEL_REQUIRE(loud.applicable && tenth.applicable && tiny.applicable && none.applicable);
    KEEL_CHECK(loud.fails);
    KEEL_CHECK(tenth.fails);
    KEEL_CHECK(tenth.cDb < loud.cDb - 10.0);
    KEEL_CHECK_NEAR(tenth.aDb, loud.aDb, 3.0);
    KEEL_CHECK_FALSE(tiny.fails);
    KEEL_CHECK(tiny.cDb < -60.0);
    KEEL_CHECK_FALSE(none.fails);
}

// Steady material the measure was not told of - forty tones from 4 to 20 kHz, 20 dB and more above the click where the
// click is - buries an instant switch: M says so and the switch passes. Without the material the same switch fails.
KEEL_TEST(testing_measure_switch_click_lets_steady_material_bury_a_click) {
    const SwitchOptions options;
    const double threshold = threshold48k();
    std::vector<Tone> material;
    for (int i = 0; i < 40; ++i) {
        material.push_back({4000.0 + 400.0 * static_cast<double>(i) + 37.0, 0.2});
    }
    const std::size_t n = 2 * 2400 + 960 + 960;
    const std::size_t at = 2400 + 480;
    const SwitchReport bare = switchClick(switched(n, at, 1.0, 0.3), at, kPartials, threshold, options);
    const SwitchReport buried = switchClick(switched(n, at, 1.0, 0.3, material), at, kPartials, threshold, options);
    printSwitch("instant, bare", bare);
    printSwitch("instant, under forty steady tones", buried);
    KEEL_REQUIRE(bare.applicable && buried.applicable);
    KEEL_CHECK(bare.fails);
    KEEL_CHECK_FALSE(buried.fails);
    KEEL_CHECK(buried.mDb < -20.0);
}
