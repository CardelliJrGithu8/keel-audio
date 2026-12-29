// Contract under test: smoother.hpp. The 99 % convention and the settling of ExpSmoother at every
// time it accepts, per sample and at tick rate; LinearRamp's path, where a retarget starts it, and that it
// moves where single precision cannot take its step.

#include <keel/dsp/smoother.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <utility>

using namespace keel;

namespace {

struct Approach {
    double ticksTo99 = 0.0;     ///< ticks the configured time is
    double residualAt99 = 0.0;  ///< |target - value| / |step| after that many ticks
    std::int64_t settledAfter = -1; ///< ticks until settled(), or -1 within the limit
    float value = 0.0f;         ///< value when settled (or at the limit)
    bool monotone = true;       ///< every tick moved toward the target and never past it
};

[[nodiscard]] Approach approach(float seconds, std::uint32_t period, float from, float target) {
    dsp::ExpSmoother smoother;
    smoother.configure(seconds, 48000.0, static_cast<dsp::Frames>(period));
    smoother.snap(from);
    smoother.setTarget(target);
    Approach result;
    result.ticksTo99 = static_cast<double>(seconds) * 48000.0 / static_cast<double>(period);
    const auto at99 = static_cast<std::int64_t>(std::floor(result.ticksTo99 + 0.5));
    // The residual after k configured times is 0.01^k of the step and the settle limit is 1e-6, so a
    // step of up to 1 settles within 3 of them however exact the arithmetic; a little more for the
    // single-precision coefficient.
    const auto limit = static_cast<std::int64_t>(3.1 * result.ticksTo99) + 2;
    float previous = from;
    for (std::int64_t tick = 1; tick <= limit; ++tick) {
        const float value = smoother.tick();
        const bool toward = from < target ? (value >= previous && value <= target) : (value <= previous && value >= target);
        result.monotone = result.monotone && toward;
        previous = value;
        if (tick == at99) {
            result.residualAt99 = std::fabs(static_cast<double>(target) - static_cast<double>(value)) /
                                  std::fabs(static_cast<double>(target) - static_cast<double>(from));
        }
        if (smoother.settled()) {
            result.settledAfter = tick;
            break;
        }
    }
    result.value = previous;
    return result;
}

} // namespace

KEEL_TEST(dsp_exp_smoother_settles_on_its_target_where_single_precision_cannot_take_the_next_step) {
    // The review of 2026-09-30 (K8): a tick computes target + a * (value - target), and once
    // (1 - a) of the residual is under half an ulp of the value it rounds back to the value it
    // started from. From then on nothing moves, and the residual - 2e-6 at 0.2 s, 5.8e-4 at 60 s at
    // tick rate, 1.9 % at 60 s per sample - stays above the settle limit for good: settled() never
    // becomes true, and per sample at 60 s the 99 % convention fails as well. Every case here must
    // settle exactly on its target within three times its 99 % time (the residual is 0.01^3 = 1e-6
    // of the step by then, the settle limit), approach it monotonically, and be within 1 % of the
    // step when its configured time has elapsed - 1.02 %, for what single precision does to the
    // coefficient and to 90 000 roundings at 60 s per tick (1.011 % with or without the fix).
    std::uint32_t cases = 0;
    std::uint32_t failures = 0;
    for (const std::uint32_t period : {1u, 32u}) {
        for (const float seconds : {0.02f, 0.2f, 1.0f, 60.0f}) {
            for (const float target : {1.0f, 0.9f, 0.6f, 0.0f}) {
                const Approach a = approach(seconds, period, 0.25f, target);
                ++cases;
                const bool ok = a.settledAfter >= 0 && a.value == target && a.monotone && a.residualAt99 <= 0.0102;
                if (!ok) {
                    ++failures;
                }
                if (target == 0.9f || !ok) {
                    std::printf("    period %2u, %5.2f s, 0.25 -> %.1f: settled after %lld ticks (%.2f x the 99 %% time), "
                                "residual at the 99 %% time %.4f %%, value %.9g%s%s\n",
                                period, static_cast<double>(seconds), static_cast<double>(target),
                                static_cast<long long>(a.settledAfter),
                                a.settledAfter < 0 ? -1.0 : static_cast<double>(a.settledAfter) / a.ticksTo99,
                                100.0 * a.residualAt99, static_cast<double>(a.value), a.monotone ? "" : ", NOT monotone",
                                ok ? "" : "  <- FAILS");
                }
            }
        }
    }
    std::printf("    %u of %u cases settle on the target\n", cases - failures, cases);
    KEEL_CHECK_EQ(failures, 0u);
}

KEEL_TEST(dsp_exp_smoother_moves_exactly_as_before_until_single_precision_stalls) {
    // The stall fix must not touch an approach that is still progressing: these values were taken
    // from the arithmetic the smoother has always done, target + a * (value - target), computed here
    // in the same single precision, tick by tick, until the first tick that makes no progress.
    for (const std::uint32_t period : {1u, 32u}) {
        for (const float seconds : {0.005f, 0.02f, 0.5f}) {
            dsp::ExpSmoother smoother;
            smoother.configure(seconds, 48000.0, static_cast<dsp::Frames>(period));
            smoother.snap(0.25f);
            smoother.setTarget(0.9f);
            const float a = smoother.coefficient();
            float reference = 0.25f;
            std::uint32_t identical = 0;
            bool same = true;
            for (std::uint32_t tick = 0; tick < 200000 && !smoother.settled(); ++tick) {
                const float next = 0.9f + a * (reference - 0.9f);
                if (next == reference) {
                    break; // the reference has stalled: from here the smoother takes its own way home
                }
                reference = next;
                const float value = smoother.tick();
                if (smoother.settled()) {
                    break; // the settle snap, which has always moved the last residual onto the target
                }
                same = same && value == reference;
                ++identical;
            }
            std::printf("    period %2u, %.3f s: %u ticks identical to the plain recurrence\n", period,
                        static_cast<double>(seconds), identical);
            KEEL_CHECK(same);
            KEEL_CHECK(identical > 0u);
        }
    }
}

namespace {

/// One ulp of the larger of two floats' magnitudes.
[[nodiscard]] double ulpOf(float a, float b) noexcept {
    const float larger = std::max(std::fabs(a), std::fabs(b));
    return static_cast<double>(std::nextafter(larger, std::numeric_limits<float>::infinity()) - larger);
}

} // namespace

KEEL_TEST(dsp_smoothers_take_their_time_in_seconds_at_every_rate) {
    // The cross-rate rule of docs/TESTING.md: at 44.1, 48 and 96 kHz, per sample and per 32-frame tick, an
    // ExpSmoother configured for T seconds is first 99 % of the way at T (the 99 % convention) to within two
    // ticks and 0.05 % of T, and a LinearRamp of T seconds settles within half a tick of T (its ticks are T
    // rounded). The 0.05 % is single precision over a long approach: the coefficient 0.01^(1/N) of N ticks
    // rounds by up to 2^-25, which alone moves the 99 % point by up to N 2^-25 / ln 100 of T (0.019 % at 0.3 s
    // per sample at 96 kHz), and every step rounds to whole ulps of the value (measured: 50 us, 0.017 %, there).
    // A time computed from a rate fixed at 48 kHz is 8.8 % long at 44.1 kHz and half at 96 kHz.
    std::uint32_t cases = 0;
    std::uint32_t failures = 0;
    double worstShare = 0.0;
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        for (const std::uint32_t period : {1u, 32u}) {
            const double tick = static_cast<double>(period) / rate;
            for (const float seconds : {0.01f, 0.05f, 0.3f}) {
                dsp::ExpSmoother smoother;
                smoother.configure(seconds, rate, static_cast<dsp::Frames>(period));
                smoother.snap(0.0f);
                smoother.setTarget(1.0f);
                std::int64_t at99 = 0;
                for (std::int64_t k = 1; k < 1000000 && at99 == 0; ++k) {
                    at99 = smoother.tick() >= 0.99f ? k : 0;
                }
                dsp::LinearRamp ramp;
                ramp.configure(seconds, rate, static_cast<dsp::Frames>(period));
                ramp.snap(0.0f);
                ramp.setTarget(1.0f);
                std::int64_t settled = 0;
                for (std::int64_t k = 1; k < 1000000 && settled == 0; ++k) {
                    static_cast<void>(ramp.tick());
                    settled = ramp.settled() ? k : 0;
                }
                const double exp99 = static_cast<double>(at99) * tick;
                const double linear = static_cast<double>(settled) * tick;
                const double t = static_cast<double>(seconds);
                // Rounding at the 0.99 boundary can move the crossing by a tick either way.
                const double allowance = 2.0 * tick + 5e-4 * t;
                const bool ok = std::fabs(exp99 - t) <= allowance && std::fabs(linear - t) <= 0.5 * tick + 1e-9;
                worstShare = std::max(worstShare, std::fabs(exp99 - t) / allowance);
                ++cases;
                failures += ok ? 0u : 1u;
                if (!ok || (period == 32u && seconds == 0.05f) || (period == 1u && seconds == 0.3f)) {
                    std::printf("    %5.0f Hz, period %2u, %.2f s: ExpSmoother 99 %% after %.6f s, LinearRamp settled after "
                                "%.6f s%s\n",
                                rate, period, t, exp99, linear, ok ? "" : "  <- FAILS");
                }
            }
        }
    }
    std::printf("    %u of %u smoother times right in seconds; the ExpSmoother's worst miss is %.0f %% of its allowance\n",
                cases - failures, cases, 100.0 * worstShare);
    KEEL_CHECK_EQ(failures, 0u);
}

KEEL_TEST(dsp_linear_ramp_moves_by_equal_steps_and_lands_on_its_target) {
    // The DSP library's mutation run OR-009 (2026-10-06, their property P1) found no test of LinearRamp's
    // path: a ramp held for 31 ticks and caught up on the 32nd passed every keel/dsp suite. From a settled
    // v0, setTarget(v1) over N ticks must read within k ulps (of the larger end) of v0 + k (v1 - v0) / N after
    // k ticks - what k float additions can round away; the review measured 3.3 ulps over 30 ticks and 78 over
    // 1000 - count its ticks down one at a time, and read v1 exactly, settled, after the Nth. Every step here is
    // thousands of ulps, so a held tick is off the line by thousands.
    std::uint32_t cases = 0;
    std::uint32_t failures = 0;
    double worstUlps = 0.0;
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        for (const float seconds : {0.001f, 0.02f, 0.05f, 0.3f}) {
            for (const std::pair<float, float>& ends : {std::pair{0.0f, 1.0f}, std::pair{0.9f, -0.4f}, std::pair{-3.0f, 12.5f}}) {
                dsp::LinearRamp ramp;
                ramp.configure(seconds, rate, 32);
                ramp.snap(ends.first);
                ramp.setTarget(ends.second);
                const std::int32_t ticks = ramp.totalTicks();
                const double step = (static_cast<double>(ends.second) - static_cast<double>(ends.first)) / ticks;
                const double ulp = ulpOf(ends.first, ends.second);
                bool ok = ramp.remainingTicks() == ticks && std::fabs(step) >= 64.0 * ulp;
                double worst = 0.0;
                for (std::int32_t k = 1; k < ticks; ++k) {
                    const double value = static_cast<double>(ramp.tick());
                    const double off = std::fabs(value - (static_cast<double>(ends.first) + k * step)) / ulp;
                    worst = std::max(worst, off);
                    ok = ok && off <= k && ramp.remainingTicks() == ticks - k && !ramp.settled();
                }
                const float last = ramp.tick();
                ok = ok && last == ends.second && ramp.value() == ends.second && ramp.settled();
                worstUlps = std::max(worstUlps, worst);
                ++cases;
                if (!ok) {
                    ++failures;
                    std::printf("    %.0f Hz, %.3f s (%d ticks), %g -> %g: off the line by up to %.1f ulps, last tick "
                                "%.9g  <- FAILS\n",
                                rate, static_cast<double>(seconds), ticks, static_cast<double>(ends.first),
                                static_cast<double>(ends.second), worst, static_cast<double>(last));
                }
            }
        }
    }
    std::printf("    %u of %u ramps linear per tick and exact at the end; the furthest off the line %.1f ulps\n",
                cases - failures, cases, worstUlps);
    KEEL_CHECK_EQ(failures, 0u);
}

KEEL_TEST(dsp_linear_ramp_moves_where_single_precision_cannot_take_its_step) {
    // Found by the DSP library's review of OR-009 (2026-10-06): a step under half an ulp of the value rounds
    // back to the value, and 1.0 -> 1.001 over 100 000 per-sample ticks held at 1.0 until its last tick and
    // jumped there. With ExpSmoother's rule (K8) a tick that would not move moves one ulp toward the target:
    // the ramp moves from its first tick, monotonically, never more than k ulps from the line after k ticks
    // and never past the target, and reads the target exactly after the last.
    std::uint32_t failures = 0;
    for (const std::pair<float, float>& ends : {std::pair{1.0f, 1.001f}, std::pair{0.25f, 0.2499f}, std::pair{-8.0f, -8.003f}}) {
        dsp::LinearRamp ramp;
        ramp.configure(100000.0f / 48000.0f, 48000.0, 1); // 100 000 ticks of one sample
        ramp.snap(ends.first);
        ramp.setTarget(ends.second);
        const std::int32_t ticks = ramp.totalTicks();
        const double step = (static_cast<double>(ends.second) - static_cast<double>(ends.first)) / ticks;
        const double ulp = ulpOf(ends.first, ends.second);
        const bool rising = ends.second > ends.first;
        float previous = ends.first;
        double worst = 0.0;
        bool monotone = true;
        bool inside = true;
        const float first = ramp.tick();
        for (std::int32_t k = 2; k < ticks; ++k) {
            const float value = ramp.tick();
            monotone = monotone && (rising ? value >= previous : value <= previous);
            inside = inside && (rising ? value <= ends.second : value >= ends.second);
            worst = std::max(worst, std::fabs(static_cast<double>(value) - (static_cast<double>(ends.first) + k * step)) / ulp / k);
            previous = value;
        }
        const float last = ramp.tick();
        const bool ok = first != ends.first && monotone && inside && worst <= 1.0 && last == ends.second && ramp.settled();
        failures += ok ? 0u : 1u;
        std::printf("    %g -> %g over %d ticks (a step of %.3g ulps): first tick %.9g, at most %.3f ulps per tick off the "
                    "line, %s, %s, last %.9g%s%s\n",
                    static_cast<double>(ends.first), static_cast<double>(ends.second), ticks, std::fabs(step) / ulp,
                    static_cast<double>(first), worst, monotone ? "monotone" : "NOT monotone",
                    inside ? "never past the target" : "PAST the target", static_cast<double>(last),
                    ramp.settled() ? "" : " (not settled)", ok ? "" : "  <- FAILS");
    }
    KEEL_CHECK_EQ(failures, 0u);
}

KEEL_TEST(dsp_linear_ramp_s_exact_law_stays_on_the_line_and_never_passes_its_target) {
    // The summed law drifts by what its additions round away, and for a step of a few ulps it drifts
    // past the target: the framework review of 2026-11-11 measured 1.0 to 1.0001 over 1 119 ticks
    // passing its target at tick 839 and stepping back 279 ulps on the last. The exact law computes
    // tick k from the start and the count: three roundings a tick, so its distance from the line does
    // not grow with the ticks. For each ramp: every tick within 4 ulps of the line (the first version
    // of this test said 1, which was wrong: 1.99 is measured), no tick turning back, none past the
    // target, the last on the target with nothing to correct.
    std::uint32_t cases = 0;
    std::uint32_t failures = 0;
    double worstUlps = 0.0;
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        for (const float seconds : {0.001f, 0.02f, 0.05f, 0.3f, 0.746f}) {
            for (const std::pair<float, float>& ends :
                 {std::pair{0.0f, 1.0f}, std::pair{0.9f, -0.4f}, std::pair{-3.0f, 12.5f}, std::pair{1.0f, 1.0001f}, std::pair{1.0001f, 1.0f},
                  std::pair{1.0f, 1.0000002f}}) {
                dsp::LinearRamp ramp;
                ramp.setLaw(dsp::RampLaw::Exact);
                ramp.configure(seconds, rate, 32);
                ramp.snap(ends.first);
                ramp.setTarget(ends.second);
                const std::int32_t ticks = ramp.totalTicks();
                const double step = (static_cast<double>(ends.second) - static_cast<double>(ends.first)) / ticks;
                const double ulp = ulpOf(ends.first, ends.second);
                const bool rising = ends.second > ends.first;
                bool ok = ramp.remainingTicks() == ticks;
                double worst = 0.0;
                float previous = ends.first;
                for (std::int32_t k = 1; k < ticks; ++k) {
                    const float value = ramp.tick();
                    const double off = std::fabs(static_cast<double>(value) - (static_cast<double>(ends.first) + k * step)) / ulp;
                    worst = std::max(worst, off);
                    ok = ok && off <= 4.0 && (rising ? value >= previous && value <= ends.second : value <= previous && value >= ends.second) &&
                         ramp.remainingTicks() == ticks - k && !ramp.settled();
                    previous = value;
                }
                const float last = ramp.tick();
                ok = ok && last == ends.second && ramp.value() == ends.second && ramp.settled() && ramp.tick() == ends.second;
                worstUlps = std::max(worstUlps, worst);
                ++cases;
                if (!ok) {
                    ++failures;
                    std::printf("    %.0f Hz, %.3f s (%d ticks), %.9g -> %.9g: off the line by up to %.2f ulps, last tick %.9g  <- FAILS\n", rate,
                                static_cast<double>(seconds), ticks, static_cast<double>(ends.first), static_cast<double>(ends.second), worst,
                                static_cast<double>(last));
                }
            }
        }
    }
    std::printf("    %u of %u exact ramps on the line at every tick; the furthest off it %.2f ulps\n", cases - failures, cases, worstUlps);
    KEEL_CHECK_EQ(failures, 0u);

    // The review's own case, under both laws: 1.0 to 1.0001 in 1 119 ticks.
    for (const dsp::RampLaw law : {dsp::RampLaw::Summed, dsp::RampLaw::Exact}) {
        dsp::LinearRamp ramp;
        ramp.setLaw(law);
        ramp.configure(1119.0f * 32.0f / 48000.0f, 48000.0, 32);
        ramp.snap(1.0f);
        ramp.setTarget(1.0001f);
        const std::int32_t ticks = ramp.totalTicks();
        std::int32_t firstPast = 0;
        float highest = 1.0f;
        for (std::int32_t k = 1; k <= ticks; ++k) {
            const float value = ramp.tick();
            if (value > 1.0001f && firstPast == 0) {
                firstPast = k;
            }
            highest = std::max(highest, value);
        }
        const double past = (static_cast<double>(highest) - static_cast<double>(1.0001f)) / ulpOf(1.0f, 1.0001f);
        std::printf("    1.0 to 1.0001 in %d ticks, %s: %s; the highest value is %.0f ulps past the target\n", ticks,
                    law == dsp::RampLaw::Summed ? "summed" : "exact",
                    firstPast == 0 ? "never past its target" : "past its target from a tick before the last", past);
        if (law == dsp::RampLaw::Exact) {
            KEEL_CHECK_EQ(firstPast, 0);
        } else {
            KEEL_CHECK(firstPast > 0); // what the summed law does, and keeps doing: saved sounds were made with it
        }
        KEEL_CHECK_EQ(ramp.value(), 1.0001f);
    }

    // A law may change between ticks: the ramp in flight goes on, on the line from where it began.
    dsp::LinearRamp switched;
    switched.configure(0.02f, 48000.0, 32);
    switched.snap(0.0f);
    switched.setTarget(1.0f);
    const std::int32_t ticks = switched.totalTicks();
    for (std::int32_t k = 0; k < ticks / 2; ++k) {
        static_cast<void>(switched.tick());
    }
    switched.setLaw(dsp::RampLaw::Exact);
    const float after = switched.tick();
    KEEL_CHECK_NEAR(after, static_cast<float>(ticks / 2 + 1) / static_cast<float>(ticks), 1.0e-6f);
    while (!switched.settled()) {
        static_cast<void>(switched.tick());
    }
    KEEL_CHECK_EQ(switched.value(), 1.0f);
    // And the default is the summed law: a ramp nobody told anything is what it always was.
    KEEL_CHECK(dsp::LinearRamp{}.law() == dsp::RampLaw::Summed);
}

KEEL_TEST(dsp_linear_ramp_retargets_from_where_it_is) {
    // OR-009's property P2: value() just after setTarget() is value() just before it, from every state -
    // after snap(), mid-ramp, settled at the end of a ramp, and through a configure() mid-ramp - and the
    // new ramp runs in equal steps from there. A setTarget() that restarted every ramp from 0 survived the
    // mutation run. Retargeting to the current value settles at once, as smoother.hpp says.
    dsp::LinearRamp ramp;
    ramp.configure(0.02f, 48000.0, 32); // 30 ticks
    const auto retarget = [&ramp](float target, const char* from) {
        const float before = ramp.value();
        ramp.setTarget(target);
        const float after = ramp.value();
        std::printf("    retarget to %g from %s: %.9g before, %.9g after\n", static_cast<double>(target), from,
                    static_cast<double>(before), static_cast<double>(after));
        return after == before;
    };
    ramp.snap(0.7f);
    KEEL_CHECK(retarget(0.2f, "a snap"));
    for (int k = 0; k < 10; ++k) {
        static_cast<void>(ramp.tick());
    }
    const float middle = ramp.value();
    KEEL_CHECK(retarget(-0.5f, "mid-ramp"));
    // The new ramp starts where the old one was, with the full duration.
    KEEL_CHECK_EQ(ramp.remainingTicks(), ramp.totalTicks());
    const double step = (-0.5 - static_cast<double>(middle)) / ramp.totalTicks();
    double worst = 0.0;
    for (std::int32_t k = 1; k < ramp.totalTicks(); ++k) {
        worst = std::max(worst, std::fabs(static_cast<double>(ramp.tick()) - (static_cast<double>(middle) + k * step)) /
                                    std::fabs(step));
    }
    std::printf("    the retargeted ramp from %.6g: off the line by up to %.4f steps\n", static_cast<double>(middle), worst);
    KEEL_CHECK(worst <= 0.1);
    static_cast<void>(ramp.tick());
    KEEL_CHECK(ramp.settled() && ramp.value() == -0.5f);
    KEEL_CHECK(retarget(0.3f, "the end of a ramp"));
    for (int k = 0; k < 7; ++k) {
        static_cast<void>(ramp.tick());
    }
    const float beforeConfigure = ramp.value();
    ramp.configure(0.05f, 48000.0, 32); // restarts from the current value with the new duration
    KEEL_CHECK_EQ(ramp.value(), beforeConfigure);
    KEEL_CHECK_EQ(ramp.remainingTicks(), ramp.totalTicks());
    const float current = ramp.value();
    ramp.setTarget(current);
    KEEL_CHECK(ramp.settled() && ramp.value() == current);
}
