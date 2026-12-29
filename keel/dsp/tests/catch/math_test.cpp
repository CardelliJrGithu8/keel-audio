#include <keel/dsp/math.hpp>

#include <keel/testing/realtime_check.hpp>
#include <keel/base/rt_guard.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

// Contract under test: math.h documents an error bound for every fast approximation and the
// tests below are the ceilings the header promises. Sweep densities are lower than the
// "step 1e-6" of the design note so that a debug (and sanitiser) build stays inside the
// per-file budget; the errors of these polynomials are smooth in the argument, so a 1e-5-ish
// step finds the same maxima. Every measured maximum is quoted next to its ceiling.

namespace dsp = keel::dsp;
using keel::testing::RealtimeProbe;
using dsp::ScopedFlushDenormals;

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

/// Test-local deterministic bit source. <random> distributions are implementation defined and
/// are forbidden in this repository's tests.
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

/// Uniform double in [0, 1) from a 53-bit field.
[[nodiscard]] double uniform01(SplitMix64& rng) noexcept
{
    return static_cast<double>(rng.next() >> 11) * 0x1p-53;
}

/// Point i of n+1 spanning [lo, hi]. The interpolation is done in double and rounded once, so
/// the endpoints are exactly lo and hi and no interior point can drift outside a clamp range.
[[nodiscard]] float sweepPoint(double lo, double hi, int i, int n) noexcept
{
    return static_cast<float>(lo + (hi - lo) * (static_cast<double>(i) / static_cast<double>(n)));
}

[[nodiscard]] double refSin(float turns) noexcept
{
    return std::sin(dsp::kTwoPiD * static_cast<double>(turns));
}

[[nodiscard]] double refCos(float turns) noexcept
{
    return std::cos(dsp::kTwoPiD * static_cast<double>(turns));
}

[[nodiscard]] double absError(float measured, double reference) noexcept
{
    return std::fabs(static_cast<double>(measured) - reference);
}

[[nodiscard]] double relError(float measured, double reference) noexcept
{
    return std::fabs((static_cast<double>(measured) - reference) / reference);
}

[[nodiscard]] bool sameBits(float a, float b) noexcept
{
    return std::bit_cast<std::uint32_t>(a) == std::bit_cast<std::uint32_t>(b);
}

}  // namespace

// ------------------------------------------------------------------------------------------
// Compile-time evaluation of everything math.h declares constexpr.
// ------------------------------------------------------------------------------------------

static_assert(dsp::fastFloor(0.0) == 0);
static_assert(dsp::fastFloor(-0.0) == 0);
static_assert(dsp::fastFloor(3.5) == 3);
static_assert(dsp::fastFloor(-3.5) == -4);
static_assert(dsp::fastFloor(-1.0) == -1);
static_assert(dsp::fastFloor(1099511627776.5) == 1099511627776);
static_assert(dsp::clamp(5, 0, 3) == 3);
static_assert(dsp::clamp(-5, 0, 3) == 0);
static_assert(dsp::clamp(2, 0, 3) == 2);
static_assert(dsp::lerp(1.0f, 3.0f, 0.5f) == 2.0f);
static_assert(dsp::lerp(1.0f, 3.0f, 0.0f) == 1.0f);
static_assert(dsp::lerp(1.0f, 3.0f, 1.0f) == 3.0f);
static_assert(dsp::fastPow2(0.0f) == 1.0f);
static_assert(dsp::fastPow2(10.0f) == 1024.0f);
static_assert(dsp::fastPow2(-3.0f) == 0.125f);
static_assert(dsp::fastPow2(-1000.0f) == dsp::fastPow2(-126.0f));
static_assert(dsp::fastExp(0.0f) == 1.0f);
static_assert(dsp::fastLog2(1.0f) == 0.0f);
static_assert(dsp::fastLog2(256.0f) == 8.0f);
static_assert(dsp::fastLog2(0.0f) == -126.0f);
static_assert(dsp::fastTanh(0.0f) == 0.0f);
static_assert(dsp::flushDenormal(0.0f) == 0.0f);
static_assert(dsp::flushDenormal(1.0f) == 1.0f);
static_assert(dsp::flushDenormal(std::numeric_limits<float>::min()) == std::numeric_limits<float>::min());
static_assert(dsp::flushDenormal(std::numeric_limits<float>::denorm_min()) == 0.0f);
static_assert(dsp::kAntiDenormal == 1.0e-15f);

// ------------------------------------------------------------------------------------------
// fastFloor
// ------------------------------------------------------------------------------------------

TEST_CASE("fastFloor equals std::floor over a million doubles")
{
    SplitMix64 rng{0x0F100Bu};
    bool matched = true;
    double firstBad = 0.0;
    for (int i = 0; i < 1000000; ++i) {
        // Magnitudes from 2^-2 up to 2^38 (the documented precondition is |x| < 2^62), both
        // signs, plus values sitting exactly on, just below and just above an integer.
        const double magnitude = std::exp2(static_cast<double>(rng.next() % 41u) - 2.0);
        double x = (uniform01(rng) * 2.0 - 1.0) * magnitude;
        switch (rng.next() % 5u) {
        case 1u:
            x = std::floor(x);
            break;
        case 2u:
            x = std::floor(x) - 1.0e-9;
            break;
        case 3u:
            x = std::floor(x) + 1.0e-9;
            break;
        case 4u:
            x = std::floor(x) + 0.5;
            break;
        default:
            break;
        }
        if (static_cast<double>(dsp::fastFloor(x)) != std::floor(x)) {
            matched = false;
            firstBad = x;
            break;
        }
    }
    REQUIRE(matched);
    REQUIRE(firstBad == 0.0);  // reports the first mismatching input when the check above fails
}

TEST_CASE("fastFloor handles signed zero, near-integers and huge magnitudes")
{
    const double specials[] = {0.0,
                              -0.0,
                              1.0,
                              -1.0,
                              0.5,
                              -0.5,
                              1.9999999999,
                              -1.9999999999,
                              0.9999999999999999,
                              -0.9999999999999999,
                              std::exp2(40.0) + 0.5,
                              -(std::exp2(40.0) + 0.5),
                              std::exp2(52.0) - 0.5,
                              -(std::exp2(52.0) - 0.5),
                              std::exp2(61.0),
                              -std::exp2(61.0)};
    for (const double x : specials) {
        REQUIRE(static_cast<double>(dsp::fastFloor(x)) == std::floor(x));
    }
    // -0.0 floors to an integer zero (std::floor keeps the sign, the comparison above is
    // numeric, not bitwise).
    REQUIRE(dsp::fastFloor(-0.0) == 0);
    REQUIRE(dsp::fastFloor(std::exp2(40.0) + 0.5) == (std::int64_t{1} << 40));
}

// ------------------------------------------------------------------------------------------
// wrap01
// ------------------------------------------------------------------------------------------

TEST_CASE("wrap01 returns a fraction below one and never exactly one")
{
    REQUIRE(dsp::wrap01(0.0f) == 0.0f);
    REQUIRE(dsp::wrap01(-0.0f) == 0.0f);
    REQUIRE(dsp::wrap01(0.25f) == 0.25f);
    REQUIRE(dsp::wrap01(3.5f) == 0.5f);
    REQUIRE(dsp::wrap01(-3.25f) == 0.75f);
    REQUIRE(dsp::wrap01(1.0f) == 0.0f);
    REQUIRE(dsp::wrap01(-1.0f) == 0.0f);
    // x - floor(x) rounds to exactly 1.0f for tiny negative x; the guard maps it back to 0.
    REQUIRE(dsp::wrap01(-1.0e-9f) == 0.0f);
    REQUIRE(dsp::wrap01(-std::numeric_limits<float>::denorm_min()) == 0.0f);

    SplitMix64 rng{0x517Au};
    bool inRange = true;
    for (int i = 0; i < 200000; ++i) {
        const float x = static_cast<float>((uniform01(rng) * 2.0 - 1.0) * 4000.0);
        const float r = dsp::wrap01(x);
        if (!(r >= 0.0f && r < 1.0f)) {
            inRange = false;
            break;
        }
        // Tiny negatives are the case that rounds to 1.0f.
        const float tiny = -static_cast<float>(uniform01(rng)) * 1.0e-7f;
        const float rt2 = dsp::wrap01(tiny);
        if (!(rt2 >= 0.0f && rt2 < 1.0f)) {
            inRange = false;
            break;
        }
    }
    REQUIRE(inRange);
}

// ------------------------------------------------------------------------------------------
// fastSin / fastCos
// ------------------------------------------------------------------------------------------

TEST_CASE("fastSin and fastCos stay within 1e-5 of the double reference")
{
    // Header contract: 1e-5 absolute. Measured maximum of this sweep: 2.2e-7.
    constexpr int kPoints = 600000;  // step 1e-5 turns
    double worstSin = 0.0;
    double worstCos = 0.0;
    for (int i = 0; i <= kPoints; ++i) {
        const float x = sweepPoint(-3.0, 3.0, i, kPoints);
        worstSin = std::max(worstSin, absError(dsp::fastSin(x), refSin(x)));
        worstCos = std::max(worstCos, absError(dsp::fastCos(x), refCos(x)));
    }
    REQUIRE(worstSin <= 1.0e-5);
    REQUIRE(worstCos <= 1.0e-5);
    REQUIRE(worstSin > 0.0);  // the sweep really evaluated something

    REQUIRE(dsp::fastSin(0.0f) == 0.0f);
    REQUIRE(dsp::fastCos(0.25f) == 0.0f);
    REQUIRE(std::fabs(static_cast<double>(dsp::fastSin(0.25f)) - 1.0) <= 1.0e-5);
    REQUIRE(std::fabs(static_cast<double>(dsp::fastCos(0.0f)) - 1.0) <= 1.0e-5);
    REQUIRE(std::fabs(static_cast<double>(dsp::fastCos(0.5f)) + 1.0) <= 1.0e-5);
    for (int k = -8; k <= 8; ++k) {
        REQUIRE(dsp::fastSin(static_cast<float>(k)) == 0.0f);  // exactly zero at integer turns
    }
}

TEST_CASE("fastSin and fastCos keep their accuracy at large phase magnitudes")
{
    // The phase is wrapped in float with std::floor, so accuracy must not decay with
    // magnitude. Measured maximum below: 1.8e-7 up to 1024 turns, 7.7e-8 up to 5e6 turns.
    SplitMix64 rng{0x1A26Eu};
    double worst = 0.0;
    for (int i = 0; i < 120000; ++i) {
        const float near = static_cast<float>((uniform01(rng) * 2.0 - 1.0) * 1024.0);
        worst = std::max(worst, absError(dsp::fastSin(near), refSin(near)));
        worst = std::max(worst, absError(dsp::fastCos(near), refCos(near)));
        const float far = static_cast<float>((uniform01(rng) * 2.0 - 1.0) * 5.0e6);
        worst = std::max(worst, absError(dsp::fastSin(far), refSin(far)));
        worst = std::max(worst, absError(dsp::fastCos(far), refCos(far)));
    }
    REQUIRE(worst <= 1.0e-5);

    // A full turn changes nothing: measured 1.9e-4 over [0, 1000] because turns + 1.0f is
    // itself rounded once the magnitude grows; the header only claims 1e-5 against sin.
    double worstPeriod = 0.0;
    for (int i = 0; i <= 100000; ++i) {
        const float x = sweepPoint(0.0, 1000.0, i, 100000);
        worstPeriod = std::max(worstPeriod,
                               std::fabs(static_cast<double>(dsp::fastSin(x + 1.0f)) -
                                         static_cast<double>(dsp::fastSin(x))));
    }
    REQUIRE(worstPeriod <= 1.0e-3);

    // Magnitudes past 2^23 are integers in float, so the residual is 0 and the result is 0.
    REQUIRE(dsp::fastSin(1.0e8f) == 0.0f);
    REQUIRE(std::isfinite(dsp::fastCos(1.0e8f)));
    REQUIRE(std::fabs(dsp::fastSin(1.0e30f)) <= 1.0f);
    REQUIRE(std::fabs(dsp::fastCos(1.0e30f)) <= 1.0f);
}

TEST_CASE("fastCos agrees with fastSin shifted by a quarter turn")
{
    // The header claims bit equality on [0, 0.25) and 5e-7 agreement for |turns| < 8. The
    // first holds (measured over [-0.25, 0.25]); the second does not: fastSin(turns + 0.25f)
    // rounds the shifted phase before wrapping it, which costs 3.9e-7 at |turns| = 1 and grows
    // linearly to a measured 3.0e-6 just below |turns| = 8. fastCos itself is the accurate one
    // (it shifts the wrapped residual), so this is a documentation defect, not a code defect.
    constexpr int kNear = 40000;
    bool bitExactNearZero = true;
    for (int i = 0; i <= kNear; ++i) {
        const float x = sweepPoint(-0.25, 0.25, i, kNear);
        if (!sameBits(dsp::fastCos(x), dsp::fastSin(x + 0.25f))) {
            bitExactNearZero = false;
            break;
        }
    }
    REQUIRE(bitExactNearZero);

    constexpr int kWide = 200000;
    double worstUnit = 0.0;
    double worstWide = 0.0;
    for (int i = 0; i <= kWide; ++i) {
        const float x = sweepPoint(-8.0, 8.0, i, kWide);
        worstWide = std::max(worstWide, std::fabs(static_cast<double>(dsp::fastCos(x)) -
                                                  static_cast<double>(dsp::fastSin(x + 0.25f))));
        const float unitX = sweepPoint(-1.0, 1.0, i, kWide);
        worstUnit = std::max(worstUnit, std::fabs(static_cast<double>(dsp::fastCos(unitX)) -
                                                  static_cast<double>(dsp::fastSin(unitX + 0.25f))));
    }
    REQUIRE(worstUnit <= 5.0e-7);  // measured 3.9e-7
    REQUIRE(worstWide <= 5.0e-6);  // measured 3.0e-6 (header says 5e-7; see the comment above)
}

// ------------------------------------------------------------------------------------------
// fastPow2 / fastExp
// ------------------------------------------------------------------------------------------

TEST_CASE("fastPow2 matches exp2 within 5e-7 relative over its whole clamp range")
{
    // Header contract: 5e-7 relative on [-126, 127]. Measured maximum: 1.7e-7.
    constexpr int kPoints = 253000;  // step 1e-3
    double worst = 0.0;
    for (int i = 0; i <= kPoints; ++i) {
        const float x = sweepPoint(-126.0, 127.0, i, kPoints);
        worst = std::max(worst, relError(dsp::fastPow2(x), std::exp2(static_cast<double>(x))));
    }
    REQUIRE(worst <= 5.0e-7);
    REQUIRE(worst > 0.0);
}

TEST_CASE("fastPow2 is exact at integer inputs")
{
    for (int i = -126; i <= 127; ++i) {
        REQUIRE(dsp::fastPow2(static_cast<float>(i)) == std::ldexp(1.0f, i));
    }
    REQUIRE(dsp::fastPow2(0.0f) == 1.0f);
    REQUIRE(dsp::fastPow2(-126.0f) == std::numeric_limits<float>::min());
}

TEST_CASE("fastPow2 clamps both ends to finite normals")
{
    REQUIRE(dsp::fastPow2(1000.0f) == dsp::fastPow2(127.0f));
    REQUIRE(dsp::fastPow2(-1000.0f) == dsp::fastPow2(-126.0f));
    REQUIRE(std::isfinite(dsp::fastPow2(1000.0f)));
    REQUIRE(std::isfinite(dsp::fastPow2(-1000.0f)));
    REQUIRE(std::isfinite(dsp::fastPow2(std::numeric_limits<float>::infinity())));
    REQUIRE(std::isfinite(dsp::fastPow2(-std::numeric_limits<float>::infinity())));
    // A NaN fails both comparisons of the clamp and lands on the lower bound (documented as an
    // unspecified but finite value).
    REQUIRE(std::isfinite(dsp::fastPow2(std::numeric_limits<float>::quiet_NaN())));
    REQUIRE(dsp::fastPow2(std::numeric_limits<float>::quiet_NaN()) == dsp::fastPow2(-126.0f));
    // The whole clamp range stays normal, never denormal or infinite.
    REQUIRE(dsp::fastPow2(-126.0f) >= std::numeric_limits<float>::min());
    REQUIRE(dsp::fastPow2(127.0f) <= std::numeric_limits<float>::max());
}

TEST_CASE("fastExp matches exp within its documented bounds and clamps to finite values")
{
    // Header contract: 1e-6 relative for |x| <= 10 (measured 6.0e-7) and 1e-5 over the whole
    // clamp range [-87.3, 88.0] (measured 3.9e-6).
    constexpr int kPoints = 120000;
    double worstNear = 0.0;
    double worstWide = 0.0;
    for (int i = 0; i <= kPoints; ++i) {
        const float near = sweepPoint(-10.0, 10.0, i, kPoints);
        worstNear = std::max(worstNear, relError(dsp::fastExp(near), std::exp(static_cast<double>(near))));
        const float wide = sweepPoint(-87.3, 88.0, i, kPoints);
        worstWide = std::max(worstWide, relError(dsp::fastExp(wide), std::exp(static_cast<double>(wide))));
    }
    REQUIRE(worstNear <= 1.0e-6);
    REQUIRE(worstWide <= 1.0e-5);

    REQUIRE(dsp::fastExp(0.0f) == 1.0f);
    REQUIRE(std::isfinite(dsp::fastExp(88.5f)));
    REQUIRE(std::isfinite(dsp::fastExp(1000.0f)));
    REQUIRE(std::isfinite(dsp::fastExp(-1000.0f)));
    REQUIRE(dsp::fastExp(-1000.0f) > 0.0f);
    REQUIRE(std::isfinite(dsp::fastExp(std::numeric_limits<float>::quiet_NaN())));
}

// ------------------------------------------------------------------------------------------
// fastLog2
// ------------------------------------------------------------------------------------------

TEST_CASE("fastLog2 matches log2 within the documented scaled bound")
{
    // The header's contract is |error| <= 5e-7 * max(1, |log2 x|): a float near 126 cannot
    // resolve better than 7.6e-6, so a flat 5e-7 absolute bound is unreachable at the ends of
    // the range (measured 3.9e-6 absolute near x = 1e-33). Measured scaled maximum: 1.2e-7.
    constexpr int kPoints = 254000;
    double worstScaled = 0.0;
    for (int i = 0; i <= kPoints; ++i) {
        // Stop just short of log2(FLT_MAX) so std::exp2 never produces a double that cannot be
        // narrowed to float (that narrowing would be undefined behaviour, not an infinity).
        const double exponent = -126.0 + 253.9 * (static_cast<double>(i) / static_cast<double>(kPoints));
        const float x = static_cast<float>(std::exp2(exponent));
        if (!std::isfinite(x) || x < std::numeric_limits<float>::min()) {
            continue;
        }
        const double reference = std::log2(static_cast<double>(x));
        const double error = absError(dsp::fastLog2(x), reference);
        worstScaled = std::max(worstScaled, error / std::max(1.0, std::fabs(reference)));
    }
    REQUIRE(worstScaled <= 5.0e-7);
    REQUIRE(worstScaled > 0.0);

    // Absolute 5e-7 where the header promises it outright, and over the wider decade band it
    // quotes as measured (1.7e-7 on [1/16, 16]; this sweep measures 2.4e-7).
    constexpr int kNarrow = 120000;
    double worstNarrow = 0.0;
    double worstOctave = 0.0;
    for (int i = 0; i <= kNarrow; ++i) {
        const float octave = sweepPoint(0.5, 2.0, i, kNarrow);
        worstOctave = std::max(worstOctave, absError(dsp::fastLog2(octave), std::log2(static_cast<double>(octave))));
        const double exponent = -4.0 + 8.0 * (static_cast<double>(i) / static_cast<double>(kNarrow));
        const float x = static_cast<float>(std::exp2(exponent));
        worstNarrow = std::max(worstNarrow, absError(dsp::fastLog2(x), std::log2(static_cast<double>(x))));
    }
    REQUIRE(worstOctave <= 5.0e-7);
    REQUIRE(worstNarrow <= 5.0e-7);
}

TEST_CASE("fastLog2 is exact at every power of two")
{
    for (int i = -126; i <= 127; ++i) {
        REQUIRE(dsp::fastLog2(std::ldexp(1.0f, i)) == static_cast<float>(i));
    }
}

TEST_CASE("fastLog2 is finite for zero, denormals, negatives and non-finite inputs")
{
    const float floorValue = -126.0f;
    REQUIRE(dsp::fastLog2(0.0f) == floorValue);
    REQUIRE(dsp::fastLog2(-0.0f) == floorValue);
    REQUIRE(dsp::fastLog2(std::numeric_limits<float>::min()) == floorValue);
    REQUIRE(dsp::fastLog2(std::numeric_limits<float>::denorm_min()) == floorValue);
    REQUIRE(dsp::fastLog2(-1.0f) == floorValue);
    REQUIRE(dsp::fastLog2(-1.0e30f) == floorValue);
    REQUIRE(dsp::fastLog2(std::numeric_limits<float>::quiet_NaN()) == floorValue);
    REQUIRE(dsp::fastLog2(-std::numeric_limits<float>::infinity()) == floorValue);
    // +inf clamps to FLT_MAX, whose log2 rounds to 128.
    REQUIRE(std::isfinite(dsp::fastLog2(std::numeric_limits<float>::infinity())));
    REQUIRE(dsp::fastLog2(std::numeric_limits<float>::infinity()) ==
            dsp::fastLog2(std::numeric_limits<float>::max()));

    // Every denormal is mapped to the floor without a trap or a garbage exponent.
    SplitMix64 rng{0xD3A0u};
    bool allFloor = true;
    for (int i = 0; i < 20000; ++i) {
        const std::uint32_t bits = static_cast<std::uint32_t>(rng.next()) & 0x007FFFFFu;
        const float denormal = std::bit_cast<float>(bits);
        if (dsp::fastLog2(denormal) != floorValue) {
            allFloor = false;
            break;
        }
    }
    REQUIRE(allFloor);
}

// ------------------------------------------------------------------------------------------
// fastTanh
// ------------------------------------------------------------------------------------------

TEST_CASE("fastTanh stays within 1.5e-4 of tanh, is exactly odd and saturates")
{
    // Header contract: 1.5e-4 absolute. Measured maximum: 9.6e-5, attained exactly at the
    // +-4.97 clamp.
    constexpr int kPoints = 240000;  // step 1e-4
    double worst = 0.0;
    bool odd = true;
    bool bounded = true;
    for (int i = 0; i <= kPoints; ++i) {
        const float x = sweepPoint(-12.0, 12.0, i, kPoints);
        const float y = dsp::fastTanh(x);
        worst = std::max(worst, absError(y, std::tanh(static_cast<double>(x))));
        if (!sameBits(dsp::fastTanh(-x), -y)) {
            odd = false;
        }
        if (!(std::fabs(y) <= 1.0f)) {
            bounded = false;
        }
    }
    REQUIRE(worst <= 1.5e-4);
    REQUIRE(odd);
    REQUIRE(bounded);

    // The clamp itself is the worst point; check it explicitly.
    REQUIRE(absError(dsp::fastTanh(4.97f), std::tanh(4.97)) <= 1.5e-4);
    REQUIRE(absError(dsp::fastTanh(-4.97f), std::tanh(-4.97)) <= 1.5e-4);

    REQUIRE(dsp::fastTanh(0.0f) == 0.0f);
    REQUIRE(dsp::fastTanh(100.0f) == dsp::fastTanh(4.97f));
    REQUIRE(dsp::fastTanh(-100.0f) == dsp::fastTanh(-4.97f));
    REQUIRE(std::fabs(dsp::fastTanh(1.0e30f)) <= 1.0f);
    REQUIRE(std::isfinite(dsp::fastTanh(std::numeric_limits<float>::infinity())));
    REQUIRE(std::isfinite(dsp::fastTanh(-std::numeric_limits<float>::infinity())));
    REQUIRE(std::isfinite(dsp::fastTanh(std::numeric_limits<float>::quiet_NaN())));
}

// ------------------------------------------------------------------------------------------
// Denormal hygiene
// ------------------------------------------------------------------------------------------

TEST_CASE("flushDenormal zeroes denormals and passes everything else through")
{
    REQUIRE(dsp::flushDenormal(1.0e-40f) == 0.0f);
    REQUIRE(dsp::flushDenormal(-1.0e-40f) == 0.0f);
    REQUIRE(dsp::flushDenormal(std::numeric_limits<float>::denorm_min()) == 0.0f);
    REQUIRE(dsp::flushDenormal(-std::numeric_limits<float>::denorm_min()) == 0.0f);
    REQUIRE(dsp::flushDenormal(0.0f) == 0.0f);
    REQUIRE(dsp::flushDenormal(-0.0f) == 0.0f);
    REQUIRE(dsp::flushDenormal(std::numeric_limits<float>::min()) == std::numeric_limits<float>::min());
    REQUIRE(dsp::flushDenormal(-std::numeric_limits<float>::min()) == -std::numeric_limits<float>::min());
    REQUIRE(sameBits(dsp::flushDenormal(1.0f), 1.0f));
    REQUIRE(sameBits(dsp::flushDenormal(-1.0e30f), -1.0e30f));
    // Non-finite values pass through untouched.
    REQUIRE(std::isinf(dsp::flushDenormal(std::numeric_limits<float>::infinity())));
    REQUIRE(std::isnan(dsp::flushDenormal(std::numeric_limits<float>::quiet_NaN())));

    // Exhaustive-ish: random denormal bit patterns all flush, random normals never do.
    SplitMix64 rng{0xDE40u};
    bool ok = true;
    for (int i = 0; i < 20000; ++i) {
        const auto low = static_cast<std::uint32_t>(rng.next());
        const float denormal = std::bit_cast<float>(low & 0x807FFFFFu);
        if (dsp::flushDenormal(denormal) != 0.0f) {
            ok = false;
            break;
        }
        const float normal = std::bit_cast<float>((low & 0x807FFFFFu) | 0x3F800000u);
        if (!sameBits(dsp::flushDenormal(normal), normal)) {
            ok = false;
            break;
        }
    }
    REQUIRE(ok);
}

TEST_CASE("ScopedFlushDenormals enables flush-to-zero and restores the control word")
{
    if constexpr (!ScopedFlushDenormals::supported()) {
        SKIP("flush-to-zero is not implemented for this target; the scope is a documented no-op");
    } else {
        // volatile keeps the product a runtime multiplication whatever the optimiser does.
        volatile float tiny = 1.0e-30f;
        volatile float scale = 1.0e-10f;

        const float before = tiny * scale;
        std::uint64_t savedBefore = 0;
        {
            const ScopedFlushDenormals probe;
            savedBefore = probe.savedControlWord();
        }

        float inside = 1.0f;
        {
            const ScopedFlushDenormals scope;
            inside = tiny * scale;
        }

        const float after = tiny * scale;
        std::uint64_t savedAfter = 0;
        {
            const ScopedFlushDenormals probe;
            savedAfter = probe.savedControlWord();
        }

        REQUIRE(inside == 0.0f);              // the denormal product was flushed
        REQUIRE(sameBits(after, before));     // the mode was restored behaviourally
        REQUIRE(savedAfter == savedBefore);   // and the control word bit for bit

        // Nesting is legal and the inner scope restores the outer scope's (modified) word.
        {
            const ScopedFlushDenormals outer;
            {
                const ScopedFlushDenormals inner;
                REQUIRE(tiny * scale == 0.0f);
            }
            REQUIRE(tiny * scale == 0.0f);
        }
        REQUIRE(sameBits(tiny * scale, before));
    }
}

// ------------------------------------------------------------------------------------------
// Real-time safety
// ------------------------------------------------------------------------------------------

TEST_CASE("Fast math functions are real-time safe")
{
    SilentViolations silent;
    if (!keel::base::guard::isCompiledIn()) {
        SKIP("allocation guard is compiled into Guarded test executables only");
    }

    double checksum = 0.0;
    {
        keel::testing::RealtimeProbe scope;
        for (int i = 0; i < 100000; ++i) {
            const float x = static_cast<float>(i) * 1.0e-4f - 5.0f;
            float acc = dsp::fastSin(x);
            acc += dsp::fastCos(x);
            acc += dsp::fastPow2(x);
            acc += dsp::fastExp(x);
            acc += dsp::fastLog2(dsp::fastPow2(x));
            acc += dsp::fastTanh(x);
            acc += dsp::wrap01(x);
            acc += dsp::flushDenormal(x);
            acc += dsp::lerp(-1.0f, 1.0f, dsp::clamp(x, 0.0f, 1.0f));
            acc += static_cast<float>(dsp::fastFloor(static_cast<double>(x)));
            checksum += static_cast<double>(acc) * 1.0e-6;
        }
        const ScopedFlushDenormals flush;
        checksum += static_cast<double>(dsp::fastTanh(0.5f));
    }
    REQUIRE(keel::testing::RealtimeProbe::violations() == 0);
    REQUIRE(std::isfinite(checksum));
}

TEST_CASE("The allocation guard observes the fast math translation unit")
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

// ------------------------------------------------------------------------------------------
// probit
// ------------------------------------------------------------------------------------------

namespace {

/// The inverse normal CDF to double precision, built from libm's erfc rather than from anything
/// probit() uses: Phi(x) = erfc(-x / sqrt 2) / 2 is monotone, so bisection on it inverts the
/// function independently of the fit under test.
double probitReference(double p)
{
    double lo = -40.0;
    double hi = 40.0;
    for (int i = 0; i < 200; ++i) {  // interval halves each time; 200 is far past double's reach
        const double mid = 0.5 * (lo + hi);
        const double phi = 0.5 * std::erfc(-mid / std::sqrt(2.0));
        if (phi < p) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    return 0.5 * (lo + hi);
}

} // namespace

TEST_CASE("probit matches the inverse normal CDF within the documented bound")
{
    // Contract: absolute error <= 1e-4 over the clamped range. Measured maximum quoted below.
    constexpr int kPoints = 200000;
    double worst = 0.0;
    double worstAt = 0.0;
    for (int i = 1; i < kPoints; ++i) {
        // The reference is taken at the exact value of the float that probit() is given, so this
        // measures the approximation and not the rounding of p on the way in.
        const float pf = static_cast<float>(static_cast<double>(i) / static_cast<double>(kPoints));
        const double p = static_cast<double>(pf);
        if (p < 1.0e-7 || p > 1.0 - 1.0e-7) {
            continue;
        }
        const double error = std::abs(static_cast<double>(dsp::probit(pf)) - probitReference(p));
        if (error > worst) {
            worst = error;
            worstAt = p;
        }
    }
    INFO("worst absolute error " << worst << " at p = " << worstAt);
    REQUIRE(worst <= 1.0e-4);

    // The tails too, where the branch changes and the argument is no longer uniformly spaced.
    double worstTail = 0.0;
    for (int i = 0; i <= 2000; ++i) {
        const double e = -7.0 + 6.0 * static_cast<double>(i) / 2000.0;  // p from 1e-7 to 1e-1
        const float pf = static_cast<float>(std::pow(10.0, e));
        worstTail = std::max(worstTail,
                             std::abs(static_cast<double>(dsp::probit(pf)) - probitReference(static_cast<double>(pf))));
        // The upper tail is where 1 - p cancels in float, so it is swept in its own right rather
        // than assumed to follow from the lower one by symmetry.
        const float qf = static_cast<float>(1.0 - std::pow(10.0, e));
        if (qf < 1.0f) {
            worstTail = std::max(worstTail,
                                 std::abs(static_cast<double>(dsp::probit(qf)) - probitReference(static_cast<double>(qf))));
        }
    }
    INFO("worst absolute error in the tail sweeps " << worstTail);
    REQUIRE(worstTail <= 1.0e-4);
}

TEST_CASE("probit is ordered, odd about one half, and finite for every input")
{
    // Ordered: N positions taken from the quantiles must come out in order, which is the property
    // a detune spread or a grain scatter depends on. Swept at the 1e-6 spacing the header promises
    // rather than at something more comfortable: an earlier version of this test swept at 1e-5,
    // passed, and was read as evidence for a claim the header made at every granularity.
    float previous = -std::numeric_limits<float>::infinity();
    for (int i = 1; i < 1000000; ++i) {
        const float p = static_cast<float>(static_cast<double>(i) * 1.0e-6);
        const float x = dsp::probit(p);
        REQUIRE(x >= previous);
        previous = x;
    }

    // And the promise stops where the header says it stops. At a tenth of that spacing the order
    // really does break, so 1e-6 is a measured edge and not an untested margin - without this, the
    // sweep above would pass just as happily against a contract of 1e-9.
    int inversions = 0;
    float last = dsp::probit(1.0e-7f);
    for (int i = 2; i < 2000000; ++i) {
        const float x = dsp::probit(static_cast<float>(static_cast<double>(i) * 1.0e-7));
        inversions += (x < last) ? 1 : 0;
        last = x;
    }
    INFO("inversions at a 1e-7 step: " << inversions);
    REQUIRE(inversions > 0);

    // Odd about one half wherever 1 - p is exact, so a spread is symmetric rather than nearly so.
    for (int i = 1; i < 512; ++i) {
        const float p = static_cast<float>(i) / 1024.0f;  // 1 - p is exact for these
        REQUIRE(dsp::probit(1.0f - p) == -dsp::probit(p));
    }
    REQUIRE(dsp::probit(0.5f) == 0.0f);
    REQUIRE(!std::signbit(dsp::probit(0.5f)));

    // Clamped: nothing finite or otherwise escapes as a non-finite result.
    for (const float p : {0.0f, 1.0f, -1.0f, 2.0f, -0.0f, std::numeric_limits<float>::infinity(),
                          -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()}) {
        REQUIRE(std::isfinite(dsp::probit(p)));
    }

    // The quantiles of a small set, the way a caller actually uses it: N positions, symmetric,
    // outermost pair equal and opposite.
    constexpr int kN = 7;
    for (int i = 0; i < kN / 2; ++i) {
        const float low = dsp::probit((static_cast<float>(i) + 0.5f) / static_cast<float>(kN));
        const float high = dsp::probit((static_cast<float>(kN - 1 - i) + 0.5f) / static_cast<float>(kN));
        REQUIRE(low < 0.0f);
        REQUIRE(high > 0.0f);
        REQUIRE(std::abs(low + high) <= 1.0e-6f);
    }
}
