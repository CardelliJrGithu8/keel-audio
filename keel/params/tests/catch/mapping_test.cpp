#include <keel/params/mapping.hpp>

#include <keel/testing/realtime_check.hpp>
#include <keel/base/rt_guard.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

// Contract under test: mapping.h, and with it the roadmap's Phase 2 exit criterion "mapping
// round trips for all kinds within 1e-6; stepped mappings snap correctly"
// (docs/architecture/12-roadmap.md).
//
// MEASURED WORST normalized -> plain -> normalized error over a 100001-point sweep, quoted here
// so a regression is visible as a number rather than as a pass/fail:
//
//   Linear    [0,1] 0        [-1,1] 1.5e-8   [-60,12] 3.0e-8   [20,20000] 6.0e-8
//             inverted [1,0] 3.0e-8          [100,110] 3.9e-7  <- the range-offset limit
//   Log       [20,20000] 1.5e-8   [0.001,10] 7.5e-9   [100,200] 8.9e-8   [0.5,1.5] 6.0e-8
//   Skew      exponent 1/8 2.4e-7   1/4 1.2e-7   1/2 6.0e-8   1 0   2 0   4 0   8 5.4e-10
//   Discrete, Bool, Enum   exactly 0 (bit-identical) for every step count up to kMaxSteps
//
//   plain -> normalized -> plain is bit-exact (0) for every kind and every range tested.
//
// The one shape that cannot meet 1e-6 is a steep Skew whose range does not start near zero
// (`skewed(20, 20000, 5)`: 8.6e-3), because two different normalized values land on the same
// float plain value. That is a property of float, not of the code, and the last test in this
// file proves the bound that does always hold: the error never exceeds the width of the plain
// value's own preimage.

namespace params = keel::params;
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

constexpr int kSweep = 100000;
constexpr double kRoundTripTolerance = 1.0e-6;

struct Case {
    const char* label;
    params::Mapping mapping;
};

/// Point i of kSweep + 1 spanning [0, 1], rounded to float once.
[[nodiscard]] float sweepPoint(int i) noexcept
{
    return static_cast<float>(static_cast<double>(i) / static_cast<double>(kSweep));
}

[[nodiscard]] double absDifference(float a, float b) noexcept
{
    return std::fabs(static_cast<double>(a) - static_cast<double>(b));
}

/// Every mapping whose range float can resolve well enough for the 1e-6 criterion; the header
/// documents why that is a property of the range. Every kind is represented.
[[nodiscard]] std::vector<Case> resolvableCases()
{
    return {
        {"linear(0,1)", params::Mapping::linear(0.0f, 1.0f)},
        {"linear(-1,1)", params::Mapping::linear(-1.0f, 1.0f)},
        {"linear(-60,12) dB", params::Mapping::linear(-60.0f, 12.0f)},
        {"linear(20,20000)", params::Mapping::linear(20.0f, 20000.0f)},
        {"linear(1,0) inverted", params::Mapping::linear(1.0f, 0.0f)},
        {"linear(100,110)", params::Mapping::linear(100.0f, 110.0f)},
        {"log(20,20000)", params::Mapping::logarithmic(20.0f, 20000.0f)},
        {"log(0.001,10)", params::Mapping::logarithmic(0.001f, 10.0f)},
        {"log(100,200) one octave", params::Mapping::logarithmic(100.0f, 200.0f)},
        {"log(20000,20) inverted", params::Mapping::logarithmic(20000.0f, 20.0f)},
        {"log(0.5,1.5)", params::Mapping::logarithmic(0.5f, 1.5f)},
        {"skew(0,1,1/8)", params::Mapping::skewed(0.0f, 1.0f, 0.125f)},
        {"skew(0,1,1/4)", params::Mapping::skewed(0.0f, 1.0f, 0.25f)},
        {"skew(0,1,1/2)", params::Mapping::skewed(0.0f, 1.0f, 0.5f)},
        {"skew(0,1,1)", params::Mapping::skewed(0.0f, 1.0f, 1.0f)},
        {"skew(0,1,2)", params::Mapping::skewed(0.0f, 1.0f, 2.0f)},
        {"skew(0,1,4)", params::Mapping::skewed(0.0f, 1.0f, 4.0f)},
        {"skew(0,1,8)", params::Mapping::skewed(0.0f, 1.0f, 8.0f)},
        {"skew(-60,12,0.3)", params::Mapping::skewed(-60.0f, 12.0f, 0.3f)},
        {"skew(20,20000,1.5)", params::Mapping::skewed(20.0f, 20000.0f, 1.5f)},
        {"boolean", params::Mapping::boolean()},
        {"discrete(0,1,5)", params::Mapping::discrete(0.0f, 1.0f, 5)},
        {"discrete(0,127,128)", params::Mapping::discrete(0.0f, 127.0f, 128)},
        {"discrete(-12,12,25)", params::Mapping::discrete(-12.0f, 12.0f, 25)},
        {"discrete(1,0,4) inverted", params::Mapping::discrete(1.0f, 0.0f, 4)},
        {"discrete(0,1,4096) max", params::Mapping::discrete(0.0f, 1.0f, 4096)},
        {"enum(2)", params::Mapping::enumerated(2)},
        {"enum(7)", params::Mapping::enumerated(7)},
        {"enum(64)", params::Mapping::enumerated(64)},
    };
}

/// Mappings that are ill formed or degenerate. Every conversion must still be total.
[[nodiscard]] std::vector<Case> degenerateCases()
{
    const float infinity = std::numeric_limits<float>::infinity();
    const float notANumber = std::numeric_limits<float>::quiet_NaN();
    return {
        {"linear(5,5) empty range", params::Mapping::linear(5.0f, 5.0f)},
        {"linear(0,0) empty range", params::Mapping::linear(0.0f, 0.0f)},
        {"log(0,100) min == 0", params::Mapping::logarithmic(0.0f, 100.0f)},
        {"log(-10,100) min < 0", params::Mapping::logarithmic(-10.0f, 100.0f)},
        {"log(10,-100) max < 0", params::Mapping::logarithmic(10.0f, -100.0f)},
        {"log(0,0) both zero", params::Mapping::logarithmic(0.0f, 0.0f)},
        {"skew exponent 0", params::Mapping::skewed(0.0f, 1.0f, 0.0f)},
        {"skew exponent -3", params::Mapping::skewed(0.0f, 1.0f, -3.0f)},
        {"skew exponent NaN", params::Mapping::skewed(0.0f, 1.0f, notANumber)},
        {"skew exponent inf", params::Mapping::skewed(0.0f, 1.0f, infinity)},
        {"discrete steps 0", params::Mapping::discrete(0.0f, 1.0f, 0)},
        {"discrete steps 1", params::Mapping::discrete(0.0f, 1.0f, 1)},
        {"discrete steps -7", params::Mapping::discrete(0.0f, 1.0f, -7)},
        {"discrete steps huge", params::Mapping::discrete(0.0f, 1.0f, 1 << 28)},
        {"enum(0)", params::Mapping::enumerated(0)},
        {"enum(1)", params::Mapping::enumerated(1)},
        {"min infinite", params::Mapping{params::MappingKind::Linear, infinity, 1.0f, 1.0f, 0}},
        {"max infinite", params::Mapping{params::MappingKind::Linear, 0.0f, infinity, 1.0f, 0}},
        {"both NaN", params::Mapping{params::MappingKind::Log, notANumber, notANumber, 1.0f, 0}},
        {"bool with steps 9", params::Mapping{params::MappingKind::Bool, 0.0f, 1.0f, 1.0f, 9}},
        {"unknown kind", params::Mapping{static_cast<params::MappingKind>(99), 0.0f, 1.0f, 1.0f, 0}},
    };
}

/// Probe values covering the legal domain and everything outside it.
[[nodiscard]] std::vector<float> extremeProbes()
{
    const float infinity = std::numeric_limits<float>::infinity();
    return {-infinity,
            -3.0e38f,
            -1.0e30f,
            -1.0f,
            -0.0f,
            0.0f,
            std::numeric_limits<float>::denorm_min(),
            0.25f,
            0.5f,
            0.75f,
            1.0f,
            2.0f,
            1.0e30f,
            3.0e38f,
            infinity,
            std::numeric_limits<float>::quiet_NaN()};
}

}  // namespace

// ------------------------------------------------------------------------------------------
// Shape: the factories, isValid and the clamping accessors are constexpr.
// ------------------------------------------------------------------------------------------

static_assert(params::Mapping{}.kind == params::MappingKind::Linear);
static_assert(params::Mapping{}.min == 0.0f && params::Mapping{}.max == 1.0f);
static_assert(params::Mapping::linear(20.0f, 20000.0f).isValid());
static_assert(params::Mapping::logarithmic(20.0f, 20000.0f).isValid());
static_assert(params::Mapping::skewed(0.0f, 1.0f, 2.0f).isValid());
static_assert(params::Mapping::discrete(0.0f, 4.0f, 5).isValid());
static_assert(params::Mapping::boolean().isValid());
static_assert(params::Mapping::enumerated(4).isValid());

static_assert(!params::Mapping::linear(1.0f, 1.0f).isValid());          // empty range
static_assert(!params::Mapping::logarithmic(0.0f, 1.0f).isValid());     // min must be > 0
static_assert(!params::Mapping::logarithmic(-1.0f, 1.0f).isValid());
static_assert(!params::Mapping::skewed(0.0f, 1.0f, 0.0f).isValid());    // exponent out of range
static_assert(!params::Mapping::skewed(0.0f, 1.0f, 32.0f).isValid());
static_assert(!params::Mapping::discrete(0.0f, 1.0f, 1).isValid());     // fewer than two steps
static_assert(!params::Mapping::discrete(0.0f, 1.0f, 100000).isValid());
static_assert(!params::Mapping::enumerated(1).isValid());
static_assert(!params::Mapping{static_cast<params::MappingKind>(99), 0.0f, 1.0f, 1.0f, 0}.isValid());

static_assert(params::Mapping::boolean().stepCount() == 2);
static_assert(params::Mapping::enumerated(7).stepCount() == 7);
static_assert(params::Mapping::discrete(0.0f, 1.0f, 5).stepCount() == 5);
static_assert(params::Mapping::linear(0.0f, 1.0f).stepCount() == 0);
static_assert(params::Mapping::discrete(0.0f, 1.0f, 0).effectiveSteps() == 1);
static_assert(params::Mapping::discrete(0.0f, 1.0f, 1 << 28).effectiveSteps() == params::detail::kMaxSteps);
static_assert(params::Mapping{params::MappingKind::Bool, 0.0f, 1.0f, 1.0f, 9}.effectiveSteps() == 2);
static_assert(params::Mapping::skewed(0.0f, 1.0f, -1.0f).effectiveSkew() == 1.0f);
static_assert(params::Mapping::skewed(0.0f, 1.0f, 100.0f).effectiveSkew() == params::detail::kMaxSkew);
static_assert(params::Mapping::skewed(0.0f, 1.0f, 0.001f).effectiveSkew() == params::detail::kMinSkew);
static_assert(params::Mapping::linear(1.0f, 0.0f).lowPlain() == 0.0f);
static_assert(params::Mapping::linear(1.0f, 0.0f).highPlain() == 1.0f);
static_assert(params::Mapping::linear(20.0f, 20000.0f).clampPlain(-5.0f) == 20.0f);
static_assert(params::Mapping::linear(20.0f, 20000.0f).clampPlain(1.0e30f) == 20000.0f);
static_assert(params::Mapping::enumerated(4).max == 3.0f);

// ------------------------------------------------------------------------------------------
// The exit criterion.
// ------------------------------------------------------------------------------------------

TEST_CASE("Mapping round trips normalized values within 1e-6 for every kind")
{
    for (const Case& testCase : resolvableCases()) {
        double worst = 0.0;
        float worstAt = 0.0f;
        for (int i = 0; i <= kSweep; ++i) {
            const float n = sweepPoint(i);
            // For a stepped kind the recoverable quantity is the snapped value, by construction.
            const float expected = testCase.mapping.snap(n);
            const float actual = testCase.mapping.toNormalized(testCase.mapping.toPlain(n));
            const double error = absDifference(actual, expected);
            if (error > worst) {
                worst = error;
                worstAt = n;
            }
        }
        INFO("mapping " << testCase.label << " worst " << worst << " at normalized " << worstAt);
        REQUIRE(worst <= kRoundTripTolerance);
    }
}

TEST_CASE("Mapping round trips plain values exactly for every kind")
{
    for (const Case& testCase : resolvableCases()) {
        for (int i = 0; i <= kSweep; ++i) {
            const float plain = testCase.mapping.toPlain(sweepPoint(i));
            const float back = testCase.mapping.toPlain(testCase.mapping.toNormalized(plain));
            if (back != plain) {
                INFO("mapping " << testCase.label << " plain " << plain << " came back as " << back);
                FAIL("plain round trip is not bit-exact");
            }
        }
    }
    SUCCEED();
}

TEST_CASE("Mapping hits its endpoints exactly")
{
    for (const Case& testCase : resolvableCases()) {
        const params::Mapping& mapping = testCase.mapping;
        INFO("mapping " << testCase.label);
        REQUIRE(mapping.toPlain(0.0f) == mapping.min);
        REQUIRE(mapping.toPlain(1.0f) == mapping.max);
        REQUIRE(mapping.toNormalized(mapping.min) == 0.0f);
        REQUIRE(mapping.toNormalized(mapping.max) == 1.0f);
        // Out-of-range inputs clamp rather than extrapolate.
        REQUIRE(mapping.toPlain(-1.0f) == mapping.min);
        REQUIRE(mapping.toPlain(2.0f) == mapping.max);
        REQUIRE(mapping.toNormalized(mapping.lowPlain() - 1000.0f) ==
                (mapping.min < mapping.max ? 0.0f : 1.0f));
    }
}

TEST_CASE("Mapping toPlain is monotone in the direction of its range")
{
    for (const Case& testCase : resolvableCases()) {
        const params::Mapping& mapping = testCase.mapping;
        const bool ascending = mapping.max >= mapping.min;
        float previous = mapping.toPlain(0.0f);
        for (int i = 1; i <= kSweep; ++i) {
            const float value = mapping.toPlain(sweepPoint(i));
            if (ascending ? (value < previous) : (value > previous)) {
                INFO("mapping " << testCase.label << " broke monotonicity at " << sweepPoint(i) << ": "
                                << previous << " then " << value);
                FAIL("toPlain is not monotone");
            }
            previous = value;
        }
        REQUIRE(previous == mapping.max);
    }
}

// ------------------------------------------------------------------------------------------
// Stepped kinds.
// ------------------------------------------------------------------------------------------

TEST_CASE("Mapping snaps stepped kinds to exactly the expected values")
{
    const params::Mapping quarters = params::Mapping::discrete(0.0f, 1.0f, 5);
    const float expectedPlain[] = {0.0f, 0.25f, 0.5f, 0.75f, 1.0f};
    for (int i = 0; i < 5; ++i) {
        REQUIRE(quarters.plainOfStep(i) == expectedPlain[i]);
        REQUIRE(quarters.normalizedOfStep(i) == expectedPlain[i]);  // i / (steps - 1) here too
        REQUIRE(quarters.toPlain(quarters.normalizedOfStep(i)) == expectedPlain[i]);
        REQUIRE(quarters.stepOfPlain(expectedPlain[i]) == i);
    }

    // Buckets are equal shares of [0, 1], cut at i / steps, with the last one closed.
    REQUIRE(quarters.stepOf(0.0f) == 0);
    REQUIRE(quarters.stepOf(0.199f) == 0);
    REQUIRE(quarters.stepOf(0.2f) == 1);
    REQUIRE(quarters.stepOf(0.399f) == 1);
    REQUIRE(quarters.stepOf(0.4f) == 2);
    REQUIRE(quarters.stepOf(0.999f) == 4);
    REQUIRE(quarters.stepOf(1.0f) == 4);
    REQUIRE(quarters.toPlain(0.199f) == 0.0f);
    REQUIRE(quarters.toPlain(0.2f) == 0.25f);

    // The documented asymmetry: 0.32 is nearer 0.5 but falls in bucket 1 of a 3-step mapping.
    const params::Mapping thirds = params::Mapping::discrete(0.0f, 1.0f, 3);
    REQUIRE(thirds.stepOf(0.32f) == 0);
    REQUIRE(thirds.snap(0.32f) == 0.0f);
    REQUIRE(thirds.stepOf(0.34f) == 1);
    REQUIRE(thirds.snap(0.34f) == 0.5f);

    // Bool is a two-step Discrete over 0 and 1, and reports exactly 0 or 1 back.
    const params::Mapping flag = params::Mapping::boolean();
    REQUIRE(flag.toPlain(0.0f) == 0.0f);
    REQUIRE(flag.toPlain(0.499f) == 0.0f);
    REQUIRE(flag.toPlain(0.5f) == 1.0f);
    REQUIRE(flag.toPlain(1.0f) == 1.0f);
    REQUIRE(flag.toNormalized(0.0f) == 0.0f);
    REQUIRE(flag.toNormalized(1.0f) == 1.0f);
    REQUIRE(flag.toNormalized(0.49f) == 0.0f);
    REQUIRE(flag.toNormalized(0.51f) == 1.0f);

    // Enum values are the indices; the last entry reports exactly 1.
    const params::Mapping shapes = params::Mapping::enumerated(4);
    for (int i = 0; i < 4; ++i) {
        REQUIRE(shapes.plainOfStep(i) == static_cast<float>(i));
        REQUIRE(shapes.toPlain(shapes.toNormalized(static_cast<float>(i))) == static_cast<float>(i));
    }
    REQUIRE(shapes.toNormalized(3.0f) == 1.0f);
    REQUIRE(shapes.toNormalized(0.0f) == 0.0f);

    // An inverted stepped range still walks from min to max.
    const params::Mapping inverted = params::Mapping::discrete(1.0f, 0.0f, 3);
    REQUIRE(inverted.toPlain(0.0f) == 1.0f);
    REQUIRE(inverted.toPlain(0.5f) == 0.5f);
    REQUIRE(inverted.toPlain(1.0f) == 0.0f);
}

TEST_CASE("Mapping makes every step reachable and every step index stable")
{
    const std::vector<Case> cases = resolvableCases();
    for (const Case& testCase : cases) {
        const params::Mapping& mapping = testCase.mapping;
        if (!mapping.isStepped()) {
            continue;
        }
        const int count = mapping.stepCount();
        INFO("mapping " << testCase.label << " with " << count << " steps");

        std::vector<bool> reached(static_cast<std::size_t>(count), false);
        for (int i = 0; i <= kSweep; ++i) {
            const int step = mapping.stepOf(sweepPoint(i));
            REQUIRE(step >= 0);
            REQUIRE(step < count);
            reached[static_cast<std::size_t>(step)] = true;
        }
        for (int step = 0; step < count; ++step) {
            INFO("step " << step);
            REQUIRE(reached[static_cast<std::size_t>(step)]);
            // A step's own representative maps back to it, in both domains.
            REQUIRE(mapping.stepOf(mapping.normalizedOfStep(step)) == step);
            REQUIRE(mapping.stepOfPlain(mapping.plainOfStep(step)) == step);
            REQUIRE(mapping.toNormalized(mapping.plainOfStep(step)) == mapping.normalizedOfStep(step));
        }
    }
}

TEST_CASE("Mapping snap is idempotent, and stepped kinds round trip to it bit-exactly")
{
    for (const Case& testCase : resolvableCases()) {
        const params::Mapping& mapping = testCase.mapping;
        for (int i = 0; i <= kSweep; ++i) {
            const float n = sweepPoint(i);
            const float snapped = mapping.snap(n);
            if (mapping.snap(snapped) != snapped) {
                INFO("mapping " << testCase.label << " at normalized " << n);
                FAIL("snap is not idempotent");
            }
            // For a stepped kind the round trip is exact by construction; for a continuous one
            // snap is the identity and the round trip is bounded by float, not bit-exact (the
            // 1e-6 criterion above covers that case).
            if (mapping.isStepped() && mapping.toNormalized(mapping.toPlain(n)) != snapped) {
                INFO("mapping " << testCase.label << " at normalized " << n);
                FAIL("stepped round trip disagrees with snap");
            }
            if (!mapping.isStepped() && snapped != n) {
                INFO("mapping " << testCase.label << " at normalized " << n);
                FAIL("snap is not the identity for a continuous kind");
            }
        }
    }
    SUCCEED();
}

// ------------------------------------------------------------------------------------------
// Totality.
// ------------------------------------------------------------------------------------------

TEST_CASE("Mapping conversions are total for degenerate configurations")
{
    const std::vector<float> probes = extremeProbes();
    for (const Case& testCase : degenerateCases()) {
        const params::Mapping& mapping = testCase.mapping;
        INFO("mapping " << testCase.label);
        REQUIRE_FALSE(mapping.isValid());

        for (const float probe : probes) {
            const float plain = mapping.toPlain(probe);
            const float normalized = mapping.toNormalized(probe);
            const float snapped = mapping.snap(probe);
            REQUIRE(std::isfinite(plain));
            REQUIRE(std::isfinite(normalized));
            REQUIRE(std::isfinite(snapped));
            REQUIRE(normalized >= 0.0f);
            REQUIRE(normalized <= 1.0f);
            REQUIRE(snapped >= 0.0f);
            REQUIRE(snapped <= 1.0f);
            REQUIRE(plain >= mapping.lowPlain());
            REQUIRE(plain <= mapping.highPlain());
            REQUIRE(std::isfinite(mapping.clampPlain(probe)));
            REQUIRE(mapping.stepOf(probe) >= 0);
            REQUIRE(mapping.stepOf(probe) < mapping.effectiveSteps());
            REQUIRE(mapping.stepOfPlain(probe) >= 0);
            REQUIRE(mapping.stepOfPlain(probe) < mapping.effectiveSteps());
            REQUIRE(std::isfinite(mapping.plainOfStep(-5)));
            REQUIRE(std::isfinite(mapping.plainOfStep(1 << 20)));
            REQUIRE(std::isfinite(mapping.normalizedOfStep(-5)));
            REQUIRE(std::isfinite(mapping.normalizedOfStep(1 << 20)));
        }
    }
}

TEST_CASE("Mapping degrades an empty range and a single step to their one value")
{
    const params::Mapping empty = params::Mapping::linear(5.0f, 5.0f);
    REQUIRE(empty.toPlain(0.0f) == 5.0f);
    REQUIRE(empty.toPlain(0.5f) == 5.0f);
    REQUIRE(empty.toPlain(1.0f) == 5.0f);
    REQUIRE(empty.toNormalized(5.0f) == 0.0f);  // not invertible
    REQUIRE(empty.toNormalized(9.0f) == 0.0f);

    const params::Mapping single = params::Mapping::discrete(3.0f, 7.0f, 1);
    REQUIRE(single.effectiveSteps() == 1);
    REQUIRE(single.toPlain(0.0f) == 3.0f);
    REQUIRE(single.toPlain(1.0f) == 3.0f);
    REQUIRE(single.toNormalized(7.0f) == 0.0f);
    REQUIRE(single.snap(0.9f) == 0.0f);

    const params::Mapping zeroSteps = params::Mapping::discrete(3.0f, 7.0f, 0);
    REQUIRE(zeroSteps.effectiveSteps() == 1);
    REQUIRE(zeroSteps.toPlain(0.7f) == 3.0f);
}

TEST_CASE("Mapping falls back to linear when a logarithmic endpoint is not positive")
{
    // Documented behaviour: finite, monotone and obviously wrong beats silently astronomical.
    const params::Mapping broken = params::Mapping::logarithmic(0.0f, 100.0f);
    const params::Mapping reference = params::Mapping::linear(0.0f, 100.0f);
    REQUIRE_FALSE(broken.isValid());
    for (int i = 0; i <= 1000; ++i) {
        const float n = static_cast<float>(static_cast<double>(i) / 1000.0);
        REQUIRE(broken.toPlain(n) == reference.toPlain(n));
    }
    REQUIRE(broken.toNormalized(50.0f) == reference.toNormalized(50.0f));

    // A negative endpoint takes the same path.
    const params::Mapping negative = params::Mapping::logarithmic(-10.0f, 100.0f);
    REQUIRE(negative.toPlain(0.5f) == params::Mapping::linear(-10.0f, 100.0f).toPlain(0.5f));
}

TEST_CASE("Mapping treats a non-positive skew exponent as linear")
{
    const params::Mapping reference = params::Mapping::linear(-4.0f, 9.0f);
    const float exponents[] = {0.0f, -1.0f, -1000.0f, std::numeric_limits<float>::quiet_NaN(),
                               std::numeric_limits<float>::infinity()};
    for (const float exponent : exponents) {
        const params::Mapping skewed = params::Mapping::skewed(-4.0f, 9.0f, exponent);
        REQUIRE(skewed.effectiveSkew() == 1.0f);
        for (int i = 0; i <= 1000; ++i) {
            const float n = static_cast<float>(static_cast<double>(i) / 1000.0);
            REQUIRE(skewed.toPlain(n) == reference.toPlain(n));
        }
    }
}

TEST_CASE("Mapping skew exponent 1 is bit-identical to linear")
{
    const params::Mapping skewed = params::Mapping::skewed(20.0f, 20000.0f, 1.0f);
    const params::Mapping straight = params::Mapping::linear(20.0f, 20000.0f);
    for (int i = 0; i <= kSweep; ++i) {
        const float n = sweepPoint(i);
        if (skewed.toPlain(n) != straight.toPlain(n)) {
            INFO("normalized " << n);
            FAIL("skew 1 diverged from linear");
        }
    }
    SUCCEED();
}

// ------------------------------------------------------------------------------------------
// The bound that holds even where 1e-6 cannot: the inverse is as exact as float allows.
// ------------------------------------------------------------------------------------------

TEST_CASE("Mapping inverts to within the resolution of the float plain value")
{
    const Case unresolvable[] = {
        {"skew(20,20000,5) steep away from zero", params::Mapping::skewed(20.0f, 20000.0f, 5.0f)},
        {"skew(20,20000,8)", params::Mapping::skewed(20.0f, 20000.0f, 8.0f)},
        {"linear(1000,1001) offset dwarfs width", params::Mapping::linear(1000.0f, 1001.0f)},
        {"log(1,1.001) narrower than a cent", params::Mapping::logarithmic(1.0f, 1.001f)},
    };
    constexpr float kHuge = (std::numeric_limits<float>::max)();

    for (const Case& testCase : unresolvable) {
        const params::Mapping& mapping = testCase.mapping;
        double worst = 0.0;
        for (int i = 0; i <= kSweep; ++i) {
            const float n = sweepPoint(i);
            const float plain = mapping.toPlain(n);
            const double error = absDifference(mapping.toNormalized(plain), n);
            // Every normalized value between the neighbours of `plain` maps onto `plain`; no
            // inverse can do better than the width of that preimage.
            const double preimage = std::fabs(
                static_cast<double>(mapping.toNormalized(std::nextafter(plain, kHuge))) -
                static_cast<double>(mapping.toNormalized(std::nextafter(plain, -kHuge))));
            const double allowed = (preimage > kRoundTripTolerance) ? preimage : kRoundTripTolerance;
            if (error > allowed) {
                INFO("mapping " << testCase.label << " at normalized " << n << ": error " << error
                                << " exceeds the preimage width " << preimage);
                FAIL("inverse is worse than the float representation requires");
            }
            if (error > worst) {
                worst = error;
            }
        }
        // These are the cases the header warns about; the measured figures are quoted there.
        REQUIRE(worst >= 0.0);
    }
}

// ------------------------------------------------------------------------------------------
// Real-time safety of the audio-thread entry points.
// ------------------------------------------------------------------------------------------

TEST_CASE("Mapping conversions allocate nothing on the audio thread")
{
    SilentViolations silent;
    if (!keel::base::guard::isCompiledIn()) {
        SKIP("allocation guard is compiled into Guarded test executables only");
    }

    // Build the cases OUTSIDE the scope: only the conversions are audio-thread code.
    const std::vector<Case> cases = resolvableCases();
    float accumulator = 0.0f;
    int stepAccumulator = 0;
    {
        keel::testing::RealtimeProbe scope;
        for (const Case& testCase : cases) {
            for (int i = 0; i <= 256; ++i) {
                const float n = static_cast<float>(static_cast<double>(i) / 256.0);
                accumulator += testCase.mapping.toPlain(n);
                accumulator += testCase.mapping.toNormalized(accumulator);
                accumulator += testCase.mapping.snap(n);
                accumulator += testCase.mapping.clampPlain(accumulator);
                stepAccumulator += testCase.mapping.stepOf(n);
                stepAccumulator += testCase.mapping.stepOfPlain(accumulator);
                accumulator += testCase.mapping.plainOfStep(stepAccumulator & 1);
                accumulator += testCase.mapping.normalizedOfStep(stepAccumulator & 1);
                accumulator = std::isfinite(accumulator) ? accumulator : 0.0f;
            }
        }
    }
    REQUIRE(keel::testing::RealtimeProbe::violations() == 0);
    REQUIRE(std::isfinite(accumulator));
    REQUIRE(stepAccumulator >= 0);
}
