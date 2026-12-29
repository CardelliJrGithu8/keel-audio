// Contract under test: dynamics_types.hpp's detail::CascadeGlide, the two cascaded smoothers the
// compressor's and the limiter's settings glide through - each stage, and the pair, settle in the same
// number of seconds at 44.1, 48 and 96 kHz.

#include <keel/dsp/dynamics_types.hpp>
#include <keel/testing/test.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>

using namespace keel;

namespace {

constexpr dsp::Frames kInterval = 32;
constexpr float kSeconds = 0.05f;

/// Ticks until `next()` first reads 0.99 or more, a step from 0 to 1 having been set; -1 within 10 s.
template <class Next>
[[nodiscard]] std::int64_t ticksTo99(double rate, Next&& next) {
    const auto limit = static_cast<std::int64_t>(10.0 * rate / kInterval);
    for (std::int64_t tick = 1; tick <= limit; ++tick) {
        if (next() >= 0.99f) {
            return tick;
        }
    }
    return -1;
}

} // namespace

KEEL_TEST(dsp_cascade_glide_settles_in_the_same_seconds_at_every_rate) {
    // The DSP library's mutation run OR-009 (2026-10-06, its property P3): a configure() that set the first
    // stage up at a fixed 48 kHz passed every suite, because the glides ran at 44.1 kHz only under
    // block-plan relations, which a wrong time keeps. Each stage's 99 % time is the configured 50 ms to
    // within a tick and a half (a tick is when it is read), and the pair's - about 1.44 times one stage's,
    // dynamics_types.hpp says - is the same at every rate to within two ticks of the coarsest rate, 1.45 ms.
    // The fixed first stage settles in 54.4 ms at 44.1 kHz and 25 ms at 96 kHz.
    std::uint32_t failures = 0;
    double pairAt48 = 0.0;
    for (const double rate : {48000.0, 44100.0, 96000.0}) {
        const double tick = kInterval / rate;
        dsp::detail::CascadeGlide glide;
        glide.configure(kSeconds, rate, kInterval);
        double stageSeconds[2] = {};
        for (int stage = 0; stage < 2; ++stage) {
            dsp::ExpSmoother& smoother = stage == 0 ? glide.first : glide.second;
            smoother.snap(0.0f);
            smoother.setTarget(1.0f);
            stageSeconds[stage] = static_cast<double>(ticksTo99(rate, [&smoother]() { return smoother.tick(); })) * tick;
        }
        glide.jump(0.0f);
        glide.setTarget(1.0f);
        const double pair = static_cast<double>(ticksTo99(rate, [&glide]() { return glide.tick(); })) * tick;
        if (rate == 48000.0) {
            pairAt48 = pair;
        }
        const bool stagesOk =
            std::fabs(stageSeconds[0] - static_cast<double>(kSeconds)) <= 1.5 * tick && std::fabs(stageSeconds[1] - static_cast<double>(kSeconds)) <= 1.5 * tick;
        const bool pairOk = std::fabs(pair - pairAt48) <= 2.0 * kInterval / 44100.0;
        failures += stagesOk && pairOk ? 0u : 1u;
        std::printf("    %5.0f Hz: first stage %.2f ms, second %.2f ms, the pair %.2f ms to 99 %% (%.2f x one stage)%s\n",
                    rate, 1e3 * stageSeconds[0], 1e3 * stageSeconds[1], 1e3 * pair, pair / static_cast<double>(kSeconds),
                    stagesOk && pairOk ? "" : "  <- FAILS");
    }
    KEEL_CHECK_EQ(failures, 0u);
}
