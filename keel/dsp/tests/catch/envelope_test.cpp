#include <keel/dsp/envelope.hpp>

#include <keel/testing/realtime_check.hpp>
#include <keel/base/rt_guard.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdint>
#include <limits>
#include <type_traits>
#include <vector>

using keel::testing::RealtimeProbe;
using keel::dsp::Adsr;
using Stage = Adsr::Stage;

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

struct SplitMix64 {
    std::uint64_t state;

    constexpr std::uint64_t next() noexcept
    {
        std::uint64_t z = (state += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
};

// 48 kHz with a 32-frame control period: 1500 ticks per second, so 10 ms is 15 ticks, 100 ms
// is 150 and 200 ms is 300. Every timing expectation below is written in those ticks.
constexpr double kSampleRate = 48000.0;
constexpr keel::dsp::Frames kPeriod = 32;
constexpr int kAttackTicks = 15;
constexpr int kDecayTicks = 150;
constexpr int kReleaseTicks = 300;

[[nodiscard]] Adsr makeEnvelope(float attackS = 0.01f, float decayS = 0.1f, float sustain = 0.5f,
                                float releaseS = 0.2f)
{
    Adsr env;
    env.configure(kSampleRate, kPeriod);
    env.setTimes(attackS, decayS, sustain, releaseS);
    return env;
}

/// Gates on and runs the attack to completion, leaving the envelope at exactly 1.0 in Decay.
void runAttack(Adsr& env)
{
    env.gate(true);
    for (int i = 0; i < kAttackTicks; ++i) {
        static_cast<void>(env.tick());
    }
}

[[nodiscard]] double absDiff(float a, float b) noexcept
{
    return std::fabs(static_cast<double>(a) - static_cast<double>(b));
}

}  // namespace

// The envelope owns no heap memory and must be storable in contiguous voice arrays.
static_assert(std::is_trivially_copyable_v<Adsr>);
static_assert(std::is_nothrow_default_constructible_v<Adsr>);
static_assert(sizeof(Adsr) <= 64, "Adsr grew unexpectedly");
static_assert(keel::dsp::kEnvelopeIdleLevel == 1.0e-4f);
static_assert(keel::dsp::kMaxEnvelopeSeconds == 60.0f);

TEST_CASE("Adsr default state is Idle and silent")
{
    Adsr env;
    REQUIRE(env.stage() == Stage::Idle);
    REQUIRE_FALSE(env.active());
    REQUIRE(env.value() == 0.0f);
    REQUIRE(env.tick() == 0.0f);

    // Unconfigured: one tick per second, so every stage is the single-tick minimum.
    REQUIRE(env.attackTicks() == 1);
    REQUIRE(env.decayTicks() == 1);
    REQUIRE(env.releaseTicks() == 1);
}

TEST_CASE("Adsr converts times to ticks and clamps its arguments")
{
    Adsr env = makeEnvelope();
    REQUIRE(env.tickRate() == kSampleRate / 32.0);
    REQUIRE(env.attackTicks() == kAttackTicks);
    REQUIRE(env.decayTicks() == kDecayTicks);
    REQUIRE(env.releaseTicks() == kReleaseTicks);
    REQUIRE(env.sustain() == 0.5f);

    // ticks = max(1, round(seconds * sampleRate / period)): 0 and negative times give one tick.
    env.setTimes(0.0f, -1.0f, 0.5f, 0.0f);
    REQUIRE(env.attackTicks() == 1);
    REQUIRE(env.decayTicks() == 1);
    REQUIRE(env.releaseTicks() == 1);

    // Times clamp to kMaxEnvelopeSeconds (60 s = 90000 ticks here); NaN counts as 0.
    env.setTimes(1.0e9f, 60.0f, 0.5f, std::numeric_limits<float>::quiet_NaN());
    REQUIRE(env.attackTicks() == 90000);
    REQUIRE(env.decayTicks() == 90000);
    REQUIRE(env.releaseTicks() == 1);

    // The sustain level clamps to [0, 1]; NaN maps to 0.
    env.setTimes(0.01f, 0.1f, 2.0f, 0.2f);
    REQUIRE(env.sustain() == 1.0f);
    env.setTimes(0.01f, 0.1f, -3.0f, 0.2f);
    REQUIRE(env.sustain() == 0.0f);
    env.setTimes(0.01f, 0.1f, std::numeric_limits<float>::quiet_NaN(), 0.2f);
    REQUIRE(env.sustain() == 0.0f);

    // configure() rederives the tick counts from the times last set.
    env.setTimes(0.01f, 0.1f, 0.5f, 0.2f);
    env.configure(kSampleRate, 1);
    REQUIRE(env.attackTicks() == 480);
    REQUIRE(env.decayTicks() == 4800);
    REQUIRE(env.releaseTicks() == 9600);

    // The coefficients follow the documented convention.
    env.configure(kSampleRate, kPeriod);
    REQUIRE(absDiff(env.decayCoefficient(),
                    static_cast<float>(std::pow(0.01, 1.0 / static_cast<double>(kDecayTicks)))) < 1.0e-9);
    REQUIRE(absDiff(env.releaseCoefficient(),
                    static_cast<float>(std::pow(1.0e-4, 1.0 / static_cast<double>(kReleaseTicks)))) < 1.0e-9);
}

TEST_CASE("Adsr attack is linear and reaches exactly 1.0 at the expected tick")
{
    Adsr env = makeEnvelope();
    env.gate(true);
    REQUIRE(env.stage() == Stage::Attack);
    REQUIRE(absDiff(env.attackStep(), 1.0f / static_cast<float>(kAttackTicks)) < 1.0e-9);

    double worstLinearity = 0.0;
    for (int tickIndex = 1; tickIndex < kAttackTicks; ++tickIndex) {
        const float y = env.tick();
        REQUIRE(env.stage() == Stage::Attack);
        REQUIRE(y < 1.0f);
        const double expected = static_cast<double>(tickIndex) / static_cast<double>(kAttackTicks);
        worstLinearity = std::fmax(worstLinearity, std::fabs(static_cast<double>(y) - expected));
    }
    REQUIRE(worstLinearity < 1.0e-6);  // measured 6.0e-8

    // The last attack tick assigns 1.0 exactly rather than accumulating one more step.
    REQUIRE(env.tick() == 1.0f);
    REQUIRE(env.stage() == Stage::Decay);
    REQUIRE(env.active());
}

TEST_CASE("Adsr decay approaches the sustain level with the 99 % convention")
{
    Adsr env = makeEnvelope();
    runAttack(env);
    REQUIRE(env.value() == 1.0f);

    for (int i = 0; i < kDecayTicks; ++i) {
        static_cast<void>(env.tick());
    }
    // After the configured decay time 1 % of the step is left: 0.5 + 0.01 * 0.5 = 0.505.
    // Measured residual 5.000174e-3, so the 1e-5 slack covers the float accumulation.
    REQUIRE(absDiff(env.value(), 0.5f) <= 0.005 + 1.0e-5);
    REQUIRE(env.stage() == Stage::Decay);

    // Decay is monotone and eventually reports Sustain, within kEnvelopeIdleLevel of the target.
    float previous = env.value();
    for (int i = 0; i < 1000; ++i) {
        const float y = env.tick();
        REQUIRE(y <= previous);
        previous = y;
    }
    REQUIRE(env.stage() == Stage::Sustain);
    REQUIRE(absDiff(env.value(), 0.5f) <= static_cast<double>(keel::dsp::kEnvelopeIdleLevel));
    REQUIRE(env.active());
}

TEST_CASE("Adsr release reaches Idle within the configured time and is exactly 0 afterwards")
{
    Adsr env = makeEnvelope();
    runAttack(env);
    REQUIRE(env.value() == 1.0f);

    env.gate(false);
    REQUIRE(env.stage() == Stage::Release);

    int idleAtTick = -1;
    float previous = env.value();
    for (int tickIndex = 1; tickIndex <= 2 * kReleaseTicks && idleAtTick < 0; ++tickIndex) {
        const float y = env.tick();
        REQUIRE(y <= previous);
        previous = y;
        if (!env.active()) {
            idleAtTick = tickIndex;
        }
    }
    // releaseSeconds is the time from unity to -80 dB; float rounding of 300 multiplications
    // moves the crossing by at most one tick (measured: tick 301).
    REQUIRE(idleAtTick >= kReleaseTicks - 1);
    REQUIRE(idleAtTick <= kReleaseTicks + 1);
    REQUIRE(env.stage() == Stage::Idle);

    // Exactly zero, and it stays there.
    REQUIRE(env.value() == 0.0f);
    for (int i = 0; i < 100; ++i) {
        REQUIRE(env.tick() == 0.0f);
    }
    REQUIRE_FALSE(env.active());

    // gate(false) while Idle is a no-op.
    env.gate(false);
    REQUIRE(env.stage() == Stage::Idle);
    REQUIRE(env.tick() == 0.0f);
}

TEST_CASE("Adsr release from Attack or Decay starts at the current level and never increases")
{
    // Cut the note during Attack, at the top of the attack, and part-way through Decay.
    const int cutPoints[3] = {5, kAttackTicks, kAttackTicks + 40};
    const Stage expectedStages[3] = {Stage::Attack, Stage::Decay, Stage::Decay};

    for (int cut = 0; cut < 3; ++cut) {
        Adsr env = makeEnvelope();
        env.gate(true);
        for (int i = 0; i < cutPoints[cut]; ++i) {
            static_cast<void>(env.tick());
        }
        REQUIRE(env.stage() == expectedStages[cut]);

        const float level = env.value();
        REQUIRE(level > 0.0f);
        env.gate(false);
        REQUIRE(env.stage() == Stage::Release);
        REQUIRE(env.value() == level);  // gate() itself never changes the value

        // The first release tick starts from the current level, it does not jump to 1 or 0.
        const float first = env.tick();
        REQUIRE(first <= level);
        REQUIRE(absDiff(first, level * env.releaseCoefficient()) < 1.0e-7);

        float previous = first;
        for (int i = 0; i < 2 * kReleaseTicks; ++i) {
            const float y = env.tick();
            REQUIRE(y <= previous);
            previous = y;
        }
        REQUIRE_FALSE(env.active());
        REQUIRE(env.value() == 0.0f);
    }
}

TEST_CASE("Adsr gate(true) during Release retriggers legato from the current level")
{
    Adsr env = makeEnvelope();
    runAttack(env);
    env.gate(false);
    for (int i = 0; i < 100; ++i) {
        static_cast<void>(env.tick());
    }
    const float level = env.value();
    REQUIRE(level > 0.0f);
    REQUIRE(level < 1.0f);

    env.gate(true);
    REQUIRE(env.stage() == Stage::Attack);
    REQUIRE(env.value() == level);  // no drop to zero
    REQUIRE(absDiff(env.attackStep(), (1.0f - level) / static_cast<float>(kAttackTicks)) < 1.0e-7);

    // The attack resumes upward from that level and still lands on exactly 1.0.
    const float first = env.tick();
    REQUIRE(first > level);
    for (int i = 1; i < kAttackTicks; ++i) {
        static_cast<void>(env.tick());
    }
    REQUIRE(env.value() == 1.0f);
    REQUIRE(env.stage() == Stage::Decay);
}

TEST_CASE("Adsr is click-free under random gate patterns")
{
    // The per-tick change is bounded by the largest step any stage can take: the attack slope
    // (at most 1 / attackTicks, reached only from level 0) or one exponential step of a decay
    // or release. The Release -> Idle drop is at most kEnvelopeIdleLevel, well inside it.
    Adsr reference = makeEnvelope();
    const double attackBound = 1.0 / static_cast<double>(kAttackTicks);
    const double decayBound = 1.0 - static_cast<double>(reference.decayCoefficient());
    const double releaseBound = 1.0 - static_cast<double>(reference.releaseCoefficient());
    const double bound = std::fmax(attackBound, std::fmax(decayBound, releaseBound)) + 1.0e-6;

    double worstStep = 0.0;
    double worstAbove = 0.0;
    double worstBelow = 0.0;
    int retriggersDuringRelease = 0;
    int idleVisits = 0;
    int sustainVisits = 0;

    for (std::uint64_t seed = 0; seed < 4; ++seed) {
        // Two regimes: dense gating (3 % per tick) hammers retriggers, sparse gating (0.2 %)
        // leaves the envelope alone long enough to reach Sustain and Idle.
        const std::uint64_t onLimit = (seed < 2) ? 30u : 2u;
        const std::uint64_t offLimit = onLimit * 2u;
        Adsr env = makeEnvelope();
        SplitMix64 rng{0xADEull + seed * 7717ull};
        float previous = 0.0f;
        for (int i = 0; i < 100000; ++i) {
            const std::uint64_t roll = rng.next() % 1000u;
            if (roll < onLimit) {
                if (env.stage() == Stage::Release) {
                    ++retriggersDuringRelease;
                }
                env.gate(true);
            } else if (roll < offLimit) {
                env.gate(false);
            } else if (roll == 999u) {
                env.gate(true);  // on and off within the same tick
                env.gate(false);
            }
            const float y = env.tick();
            worstStep = std::fmax(worstStep, absDiff(y, previous));
            worstAbove = std::fmax(worstAbove, static_cast<double>(y) - 1.0);
            worstBelow = std::fmin(worstBelow, static_cast<double>(y));
            if (env.stage() == Stage::Idle) {
                ++idleVisits;
            }
            if (env.stage() == Stage::Sustain) {
                ++sustainVisits;
            }
            previous = y;
        }
    }

    // Measured worst step 0.066666692 against a bound of 0.066667667.
    REQUIRE(worstStep <= bound);
    REQUIRE(worstAbove <= 0.0);
    REQUIRE(worstBelow >= 0.0);
    // The pattern really exercised every path.
    REQUIRE(retriggersDuringRelease > 100);
    REQUIRE(idleVisits > 100);
    REQUIRE(sustainVisits > 100);
}

TEST_CASE("Adsr zero times give a single-tick jump")
{
    Adsr env = makeEnvelope(0.0f, 0.0f, 0.5f, 0.0f);
    REQUIRE(env.attackTicks() == 1);

    env.gate(true);
    REQUIRE(env.tick() == 1.0f);
    REQUIRE(env.stage() == Stage::Decay);

    // A zero decay time is one 99 % step, not an exact jump: the convention is the same as for
    // every other decay time.
    const float afterDecay = env.tick();
    REQUIRE(absDiff(afterDecay, 0.5f) <= 0.005 + 1.0e-6);

    env.gate(false);
    REQUIRE(env.tick() <= keel::dsp::kEnvelopeIdleLevel);
    REQUIRE(env.value() == 0.0f);
    REQUIRE_FALSE(env.active());
    REQUIRE(env.stage() == Stage::Idle);

    // A zero release from unity also finishes in one tick.
    Adsr gateOnly = makeEnvelope(0.0f, 0.0f, 1.0f, 0.0f);
    gateOnly.gate(true);
    REQUIRE(gateOnly.tick() == 1.0f);
    gateOnly.gate(false);
    REQUIRE(gateOnly.tick() == 0.0f);
    REQUIRE_FALSE(gateOnly.active());
}

TEST_CASE("Adsr glides when the sustain level changes while a note is held")
{
    Adsr env = makeEnvelope();
    runAttack(env);
    for (int i = 0; i < 400; ++i) {
        static_cast<void>(env.tick());
    }
    REQUIRE(env.stage() == Stage::Sustain);
    const float start = env.value();
    REQUIRE(absDiff(start, 0.5f) <= static_cast<double>(keel::dsp::kEnvelopeIdleLevel));

    env.setTimes(0.01f, 0.1f, 0.9f, 0.2f);
    REQUIRE(env.value() == start);  // the parameter change itself never moves the output

    const double delta = 0.9 - static_cast<double>(start);
    const double stepBound = (1.0 - static_cast<double>(env.decayCoefficient())) * delta + 1.0e-6;
    double worstStep = 0.0;
    float previous = start;
    for (int i = 0; i < 400; ++i) {
        const float y = env.tick();
        REQUIRE(y >= previous);  // monotone glide upward, no jump
        worstStep = std::fmax(worstStep, absDiff(y, previous));
        previous = y;
    }
    // Measured worst step 0.012093782 against a bound of 0.012094854.
    REQUIRE(worstStep <= stepBound);
    REQUIRE(absDiff(env.value(), 0.9f) <= 0.005);
    REQUIRE(env.stage() == Stage::Sustain);
}

TEST_CASE("Adsr never leaves a denormal in its state")
{
    // Holding a note at sustain 0 is the case the input-side anti-denormal trick cannot cover:
    // y - sustain decays geometrically toward zero. The snap at kEnvelopeDenormalGuard keeps
    // every value either normal or exactly zero.
    Adsr env = makeEnvelope(0.001f, 0.05f, 0.0f, 0.2f);
    env.gate(true);
    int denormals = 0;
    for (int i = 0; i < 100000; ++i) {
        const float y = env.tick();
        if (y != keel::dsp::flushDenormal(y)) {
            ++denormals;
        }
    }
    REQUIRE(denormals == 0);
    REQUIRE(env.value() == 0.0f);
    REQUIRE(env.active());  // still held: sustain 0 is not the same as Idle
    REQUIRE(env.stage() == Stage::Sustain);
}

TEST_CASE("Adsr reset returns to Idle and keeps the configuration")
{
    Adsr env = makeEnvelope();
    runAttack(env);
    REQUIRE(env.value() == 1.0f);

    env.reset();
    REQUIRE(env.stage() == Stage::Idle);
    REQUIRE(env.value() == 0.0f);
    REQUIRE_FALSE(env.active());
    REQUIRE(env.attackTicks() == kAttackTicks);
    REQUIRE(env.decayTicks() == kDecayTicks);
    REQUIRE(env.releaseTicks() == kReleaseTicks);
    REQUIRE(env.sustain() == 0.5f);

    // Two envelopes driven identically produce identical output: tick() is a pure function of
    // the state, so a reset envelope replays a fresh one exactly.
    Adsr fresh = makeEnvelope();
    env.gate(true);
    fresh.gate(true);
    for (int i = 0; i < 500; ++i) {
        REQUIRE(env.tick() == fresh.tick());
    }
}

TEST_CASE("Adsr entry points are real-time safe")
{
    SilentViolations silent;
    if (!keel::base::guard::isCompiledIn()) {
        SKIP("allocation guard is compiled into Guarded test executables only");
    }

    Adsr env;
    double checksum = 0.0;
    {
        keel::testing::RealtimeProbe scope;
        env.configure(kSampleRate, kPeriod);
        env.setTimes(0.005f, 0.05f, 0.6f, 0.15f);
        for (int i = 0; i < 100000; ++i) {
            if (i % 997 == 0) {
                env.gate(true);
            }
            if (i % 1301 == 0) {
                env.gate(false);
            }
            if (i % 5003 == 0) {
                env.setTimes(0.01f, 0.1f, 0.4f, 0.2f);  // calls pow(), still allocation-free
            }
            if (i % 20011 == 0) {
                env.configure(kSampleRate, kPeriod);
            }
            checksum += static_cast<double>(env.tick());
            checksum += env.active() ? 1.0 : 0.0;
            checksum += static_cast<double>(static_cast<int>(env.stage()));
        }
        env.reset();
    }
    REQUIRE(keel::testing::RealtimeProbe::violations() == 0);
    REQUIRE(checksum > 0.0);
    REQUIRE(env.stage() == Stage::Idle);
}

TEST_CASE("The allocation guard observes the envelope translation unit")
{
    SilentViolations silent;
    if (!keel::base::guard::isCompiledIn()) {
        SKIP("allocation guard is compiled into Guarded test executables only");
    }
    {
        keel::testing::RealtimeProbe scope;
        std::vector<int> grows;
        grows.resize(64);
    }
    REQUIRE(keel::testing::RealtimeProbe::violations() >= 1);
}
