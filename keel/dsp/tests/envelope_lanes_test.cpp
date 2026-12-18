// Envelope lanes against dsp::Adsr: eight lanes sharing one set of times follow eight envelopes
// with those times bit for bit through staggered gates, retriggers during every stage, live time
// changes, a zero attack and a zero sustain, over thousands of ticks.

#include <keel/dsp/envelope.hpp>
#include <keel/dsp/envelope_lanes.hpp>
#include <keel/testing/test.hpp>

#include <cstdint>
#include <cstring>

using namespace keel;

namespace {

bool sameBits(float a, float b) noexcept {
    std::uint32_t x = 0;
    std::uint32_t y = 0;
    std::memcpy(&x, &a, sizeof(x));
    std::memcpy(&y, &b, sizeof(y));
    return x == y;
}

} // namespace

KEEL_TEST(dsp_adsr_lanes_follow_the_scalar_envelope_bit_for_bit) {
    constexpr int kLanes = 8;
    constexpr double kRate = 48000.0;
    constexpr std::uint32_t kPeriod = 32;
    dsp::AdsrLanes<kLanes> lanes;
    dsp::Adsr scalar[kLanes];
    lanes.configure(kRate, kPeriod);
    for (dsp::Adsr& a : scalar) {
        a.configure(kRate, kPeriod);
    }
    const auto setTimes = [&](float attack, float decay, float sustain, float release) {
        lanes.setTimes(attack, decay, sustain, release);
        for (dsp::Adsr& a : scalar) {
            a.setTimes(attack, decay, sustain, release);
        }
    };
    setTimes(0.02f, 0.15f, 0.6f, 0.3f);
    KEEL_CHECK_EQ(lanes.attackTicks, scalar[0].attackTicks());
    KEEL_CHECK_EQ(lanes.decayTicks, scalar[0].decayTicks());
    KEEL_CHECK_EQ(lanes.releaseTicks, scalar[0].releaseTicks());
    KEEL_CHECK(sameBits(lanes.decayCoef, scalar[0].decayCoefficient()));
    KEEL_CHECK(sameBits(lanes.releaseCoef, scalar[0].releaseCoefficient()));
    KEEL_CHECK(sameBits(lanes.sustain, scalar[0].sustain()));

    // A schedule per lane: gate on at `on`, off at `off`, retriggered at `again` (during the
    // attack, the decay, the sustain, the release, after idle), then off again.
    struct Schedule {
        std::int64_t on;
        std::int64_t off;
        std::int64_t again;
        std::int64_t offAgain;
    };
    const Schedule schedules[kLanes] = {
        {0, 400, 10, 700},     // retrigger during the attack
        {5, 300, 60, 900},     // during the decay
        {8, 500, 350, 1000},   // during the sustain
        {3, 100, 150, 1200},   // during the release
        {20, 120, 2000, 2100}, // after idle
        {0, 40, 41, 60},       // a short note retriggered at once
        {100, 100, 200, 250},  // on and off at the same tick
        {7, 4000, 4500, 4600}, // held through the time changes
    };
    std::uint32_t mismatches = 0;
    for (std::int64_t t = 0; t < 5000; ++t) {
        if (t == 1500) {
            setTimes(0.0f, 0.05f, 0.0f, 0.02f); // a zero attack, a zero sustain (the denormal guard)
        }
        if (t == 3000) {
            setTimes(0.5f, 0.001f, 1.0f, 2.0f); // a slow attack, a full sustain
        }
        for (int lane = 0; lane < kLanes; ++lane) {
            const Schedule& s = schedules[lane];
            if (t == s.on || t == s.again) {
                lanes.gate(lane, true);
                scalar[lane].gate(true);
            }
            if (t == s.off || t == s.offAgain) {
                lanes.gate(lane, false);
                scalar[lane].gate(false);
            }
            const float laneValue = lanes.tick(lane);
            const float scalarValue = scalar[lane].tick();
            if (!sameBits(laneValue, scalarValue) || lanes.stageOf(lane) != scalar[lane].stage() ||
                static_cast<std::int32_t>(lanes.attackRemaining[lane]) != scalar[lane].attackRemaining() ||
                lanes.active(lane) != scalar[lane].active()) {
                ++mismatches;
            }
        }
    }
    KEEL_CHECK_EQ(mismatches, 0u);
    // Every lane went through the stages and ended where its envelope did.
    for (int lane = 0; lane < kLanes; ++lane) {
        KEEL_CHECK(sameBits(lanes.value(lane), scalar[lane].value()));
        KEEL_CHECK(lanes.stageOf(lane) == scalar[lane].stage());
    }
    KEEL_CHECK(lanes.stageOf(7) == dsp::Adsr::Stage::Release); // a 2 s release from tick 4600 outlasts the run
    lanes.reset(0);
    KEEL_CHECK(!lanes.active(0));
    KEEL_CHECK_EQ(lanes.value(0), 0.0f);
}
