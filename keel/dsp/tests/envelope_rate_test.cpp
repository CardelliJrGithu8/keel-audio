// The ADSR envelopes' stage times in seconds at 44.1, 48 and 96 kHz - the cross-rate rule of docs/TESTING.md, which
// the DSP library's mutation runs asked for (OR-009 and OR-010, 2026-10-06): a time computed from a rate fixed at
// 48 kHz passes any test that only runs at 48 kHz. envelope.hpp's binding conventions are the expected values:
// the attack is a straight line over its time rounded to ticks, the decay is 99 % of the way to the sustain level
// after its time, and the release takes its time from unity to -80 dB, where the envelope goes idle.

#include <keel/dsp/envelope.hpp>
#include <keel/dsp/envelope_lanes.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>

using namespace keel;

namespace {

struct StageSeconds {
    double attack = -1.0;  ///< to the top of the attack
    double decay = -1.0;   ///< to 99 % of the way from 1 to the sustain level
    double release = -1.0; ///< from unity to idle
};

/// Measures the three stage times of an envelope reached through `gate`, `tick`, `stage` and `active` callables,
/// configured for `seconds` each with a sustain of 0.5 (attack and decay) and of 1 (the release, from unity).
template <class Setup, class Gate, class Tick, class InAttack, class Active>
[[nodiscard]] StageSeconds measure(double tickSeconds, Setup&& setup, Gate&& gate, Tick&& tick, InAttack&& inAttack,
                                   Active&& active) {
    StageSeconds result;
    constexpr std::int64_t kLimit = 20000000;
    setup(0.5f);
    gate(true);
    std::int64_t ticks = 0;
    while (inAttack() && ticks < kLimit) {
        static_cast<void>(tick());
        ++ticks;
    }
    result.attack = static_cast<double>(ticks) * tickSeconds;
    ticks = 0;
    float level = 1.0f;
    while (std::fabs(level - 0.5f) > 0.01f * 0.5f && ticks < kLimit) {
        level = tick();
        ++ticks;
    }
    result.decay = static_cast<double>(ticks) * tickSeconds;
    setup(1.0f);
    gate(true);
    while (inAttack()) {
        static_cast<void>(tick());
    }
    gate(false);
    ticks = 0;
    while (active() && ticks < kLimit) {
        static_cast<void>(tick());
        ++ticks;
    }
    result.release = static_cast<double>(ticks) * tickSeconds;
    return result;
}

[[nodiscard]] bool near(double measured, double expected, double tolerance) noexcept {
    return std::fabs(measured - expected) <= tolerance;
}

} // namespace

KEEL_TEST(dsp_adsr_and_its_lanes_take_their_stage_times_in_seconds_at_every_rate) {
    // Per sample and per 32-frame tick, with every stage 20 ms and 300 ms: the attack reaches the top within half
    // a tick of its time (its ticks are the time rounded), the decay is 99 % of the way and the release idle
    // within two ticks and 0.05 % of their time - the rounding's half tick, the tick the level is read at, and
    // half a tick for single precision at the boundary; AdsrLanes, whose times are derived as Adsr's, the same.
    // The 0.05 % is single precision over a long approach, as for ExpSmoother (smoother_test.cpp): a stage's
    // coefficient of N ticks is rounded to float once, which alone moves its end by up to N 2^-25 / ln 100 of its
    // time (0.019 % at 0.3 s per sample at 96 kHz; half that for the release's ln 10^4), and every step rounds
    // to whole ulps of the level. A time from a rate fixed at 48 kHz is 8.8 % long at 44.1 kHz and half at 96 kHz.
    std::uint32_t cases = 0;
    std::uint32_t failures = 0;
    double worstShare = 0.0;
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        for (const dsp::Frames period : {1, 32}) {
            const double tick = static_cast<double>(period) / rate;
            for (const float seconds : {0.02f, 0.3f}) {
                dsp::Adsr adsr;
                adsr.configure(rate, period);
                const StageSeconds single = measure(
                    tick, [&](float sustain) { adsr.reset(); adsr.setTimes(seconds, seconds, sustain, seconds); },
                    [&](bool on) { adsr.gate(on); }, [&]() { return adsr.tick(); },
                    [&]() { return adsr.stage() == dsp::Adsr::Stage::Attack; }, [&]() { return adsr.active(); });
                dsp::AdsrLanes<8> lanes;
                lanes.configure(rate, period);
                constexpr int kLane = 6;
                const StageSeconds lane = measure(
                    tick, [&](float sustain) { lanes.reset(kLane); lanes.setTimes(seconds, seconds, sustain, seconds); },
                    [&](bool on) { lanes.gate(kLane, on); }, [&]() { return lanes.tick(kLane); },
                    [&]() { return lanes.stageOf(kLane) == dsp::Adsr::Stage::Attack; }, [&]() { return lanes.active(kLane); });
                const double t = static_cast<double>(seconds);
                const struct {
                    const char* name;
                    StageSeconds s;
                } measured[] = {{"Adsr", single}, {"AdsrLanes", lane}};
                const double allowance = 2.0 * tick + 5e-4 * t;
                for (const auto& [name, s] : measured) {
                    const bool ok = near(s.attack, t, 0.5 * tick + 1e-9) && near(s.decay, t, allowance) &&
                                    near(s.release, t, allowance);
                    worstShare = std::max({worstShare, std::fabs(s.decay - t) / allowance, std::fabs(s.release - t) / allowance});
                    ++cases;
                    failures += ok ? 0u : 1u;
                    if (!ok || seconds == 0.3f) {
                        std::printf("    %5.0f Hz, period %2d, %.2f s stages: attack %.6f s, decay %.6f s, release %.6f s (%s)%s\n",
                                    rate, period, t, s.attack, s.decay, s.release, name, ok ? "" : "  <- FAILS");
                    }
                }
            }
        }
    }
    std::printf("    %u of %u envelopes take their stage times in seconds; the worst decay or release miss is %.0f %% of its "
                "allowance\n",
                cases - failures, cases, 100.0 * worstShare);
    KEEL_CHECK_EQ(failures, 0u);
}
