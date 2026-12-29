#include <keel/dsp/interpolation.hpp>
#include <keel/base/roles.hpp>

#include <keel/testing/realtime_check.hpp>
#include <keel/base/rt_guard.hpp>
#include <keel/dsp/math.hpp>
#include <keel/dsp/sinc_table.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

using keel::testing::RealtimeProbe;
using keel::dsp::SincTable;
using keel::dsp::kTwoPiD;
namespace interp = keel::dsp::interp;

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
    SilentViolations(const SilentViolations&) = delete;
    SilentViolations& operator=(const SilentViolations&) = delete;
};

/// splitmix64 with a fixed seed, in the test itself so the data never depends on the platform's
/// <random> implementation.
class SplitMix64 {
public:
    explicit constexpr SplitMix64(std::uint64_t seed) noexcept : state_(seed) {}

    [[nodiscard]] std::uint64_t next() noexcept
    {
        state_ += 0x9E3779B97F4A7C15ULL;
        std::uint64_t z = state_;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31);
    }

    /// Uniform float in [-1, 1), exact multiples of 2^-23.
    [[nodiscard]] float bipolar() noexcept
    {
        return static_cast<float>(next() >> 40) / 8388608.0f - 1.0f;
    }

private:
    std::uint64_t state_;
};

/// The sinc tables are expensive to build, so the whole file shares one set, constructed once
/// outside any keel::testing::RealtimeProbe.
struct Policies {
    explicit Policies(const keel::base::NonRealtime& nrt) : sinc8(nrt, 8), sinc16(nrt, 16) {}
    SincTable sinc8;
    SincTable sinc16;
    interp::Linear linear{};
    interp::Hermite4 hermite{};
    interp::Sinc8 sinc8Policy{sinc8};
    interp::Sinc16 sinc16Policy{sinc16};
};

[[nodiscard]] const Policies& policies()
{
    static const Policies instance{keel::base::NonRealtime{}};
    return instance;
}

// Fractions of Nyquist at which the error table in sinc_table.h was measured, and the cycle
// counts that reproduce them on a 1024-frame power-of-two ring (frequency = m / 1024 cycles per
// sample). 25 and 51 are the largest counts at or below 0.05 and 0.10 of Nyquist, so the
// corresponding ceilings still bound them.
constexpr std::array<double, 4> kNyquistFractions{0.05, 0.10, 0.25, 0.50};
constexpr std::array<int, 4> kRingCycles{25, 51, 128, 256};

// Documented max |y - true| (measured value x 1.5, float rounding included). Same order as
// kNyquistFractions.
constexpr std::array<double, 4> kLinearCeilings{4.6e-3, 1.9e-2, 1.1e-1, 3.2e-1};
constexpr std::array<double, 4> kHermite4Ceilings{1.0e-4, 8.0e-4, 1.4e-2, 1.4e-1};
constexpr std::array<double, 4> kSinc8Ceilings{1.0e-3, 1.7e-3, 1.3e-3, 3.1e-3};
constexpr std::array<double, 4> kSinc16Ceilings{5.0e-5, 4.0e-5, 3.0e-5, 9.0e-5};

/// Frames whose values are unrelated to any window or kernel shape.
[[nodiscard]] std::vector<float> randomFrames(std::size_t count, std::uint64_t seed)
{
    std::vector<float> data(count);
    SplitMix64 rng(seed);
    for (float& v : data) {
        v = rng.bipolar();
    }
    return data;
}

/// read(pos) at every integer position of a guarded buffer must return the stored sample with no
/// arithmetic at all: row 0 of a sinc table is the exact delta, Hermite's c0 is y1 and Linear's
/// fraction is zero.
template <class Interp>
void requireIntegerPositionsAreExact(const Interp& interp)
{
    constexpr int kGuard = Interp::GuardFrames;
    constexpr int kLength = 512;
    const std::vector<float> storage =
        randomFrames(static_cast<std::size_t>(kLength + 2 * kGuard), 0x1234ABCDULL);
    const float* frames = storage.data() + kGuard;

    int mismatches = 0;
    for (int n = 0; n < kLength; ++n) {
        if (interp.read(frames, static_cast<double>(n)) != frames[n]) {
            ++mismatches;
        }
    }
    REQUIRE(mismatches == 0);

    // The same holds through the ring overload, including at indices far beyond 2^32 (2^40 is a
    // multiple of the 512-frame ring, so index & mask is n).
    int wrappedMismatches = 0;
    for (int n = 0; n < kLength; ++n) {
        const std::int64_t index = (std::int64_t{1} << 40) + n;
        if (interp.readWrapped(frames, 511u, index, 0.0f) != frames[n]) {
            ++wrappedMismatches;
        }
    }
    REQUIRE(wrappedMismatches == 0);
}

/// Max |read(pos) - sin(2 pi f pos)| over 128 integer positions x 64 fractional offsets.
template <class Interp>
[[nodiscard]] double sineErrorAt(const Interp& interp, double nyquistFraction)
{
    constexpr int kLength = 256;
    const double frequency = 0.5 * nyquistFraction;  // cycles per sample
    std::vector<float> buffer(static_cast<std::size_t>(kLength));
    for (int n = 0; n < kLength; ++n) {
        buffer[static_cast<std::size_t>(n)] =
            static_cast<float>(std::sin(kTwoPiD * frequency * static_cast<double>(n)));
    }
    double worst = 0.0;
    for (int n = 16; n < 144; ++n) {
        for (int j = 0; j < 64; ++j) {
            const double position = static_cast<double>(n) + static_cast<double>(j) / 64.0;
            const double y = static_cast<double>(interp.read(buffer.data(), position));
            worst = std::fmax(worst, std::fabs(y - std::sin(kTwoPiD * frequency * position)));
        }
    }
    return worst;
}

template <class Interp>
void requireSineCeilings(const Interp& interp, const std::array<double, 4>& ceilings)
{
    for (std::size_t f = 0; f < kNyquistFractions.size(); ++f) {
        const double error = sineErrorAt(interp, kNyquistFractions[f]);
        INFO("nyquist fraction " << kNyquistFractions[f] << " error " << error);
        REQUIRE(error <= ceilings[f]);
    }
}

struct FarReadResult {
    double worstError = 0.0;
    bool matchesEquivalentNearPosition = true;
};

/// Reads a 1024-frame ring holding `cycles` periods of a sine at absolute positions around
/// `base`, which is a multiple of the ring length. If the fraction were formed in float
/// (float(pos) - float(i)) every fraction beyond 2^24 would collapse to zero and both checks
/// below would fail loudly.
template <class Interp>
[[nodiscard]] FarReadResult farSineError(const Interp& interp, int cycles, double base)
{
    constexpr int kCapacity = 1024;
    constexpr std::uint32_t kMask = 1023u;
    std::vector<float> ring(static_cast<std::size_t>(kCapacity));
    const double m = static_cast<double>(cycles);
    for (int n = 0; n < kCapacity; ++n) {
        ring[static_cast<std::size_t>(n)] = static_cast<float>(
            std::sin(kTwoPiD * m * static_cast<double>(n) / static_cast<double>(kCapacity)));
    }
    FarReadResult result;
    for (int n = 0; n < 64; ++n) {
        for (int j = 0; j < 64; ++j) {
            const double nearPosition = static_cast<double>(n) + static_cast<double>(j) / 64.0;
            const float distant = interp.readWrapped(ring.data(), kMask, base + nearPosition);
            if (distant != interp.readWrapped(ring.data(), kMask, nearPosition)) {
                result.matchesEquivalentNearPosition = false;
            }
            const double truth =
                std::sin(kTwoPiD * m * nearPosition / static_cast<double>(kCapacity));
            result.worstError =
                std::fmax(result.worstError, std::fabs(static_cast<double>(distant) - truth));
        }
    }
    return result;
}

template <class Interp>
void requireFarReadsKeepPrecision(const Interp& interp, const std::array<double, 4>& ceilings)
{
    // 2^25 and 2^40; both are multiples of the 1024-frame ring.
    for (const double base : {33554432.0, 1099511627776.0}) {
        for (std::size_t f = 0; f < kRingCycles.size(); ++f) {
            const FarReadResult result = farSineError(interp, kRingCycles[f], base);
            INFO("base " << base << " cycles " << kRingCycles[f] << " error " << result.worstError);
            REQUIRE(result.matchesEquivalentNearPosition);
            REQUIRE(result.worstError <= ceilings[f]);
        }
    }
}

/// The ring index is pure modular arithmetic, so any index congruent to `equivalent` modulo the
/// capacity must give a bit-identical result.
template <class Interp>
void requireRingIndicesAreModular(const Interp& interp)
{
    constexpr std::int64_t kCapacity = 16;
    constexpr std::uint32_t kMask = 15u;
    const std::vector<float> ring = randomFrames(static_cast<std::size_t>(kCapacity), 0xFEED0001ULL);
    const std::array<std::int64_t, 5> indices{-1, -17, std::int64_t{1} << 32,
                                              (std::int64_t{1} << 32) - 3,
                                              std::numeric_limits<std::int64_t>::max() - 8};
    int mismatches = 0;
    for (const std::int64_t index : indices) {
        const std::int64_t equivalent = ((index % kCapacity) + kCapacity) % kCapacity;
        for (int j = 0; j <= 8; ++j) {
            const float frac = static_cast<float>(j) / 8.0f;
            if (interp.readWrapped(ring.data(), kMask, index, frac) !=
                interp.readWrapped(ring.data(), kMask, equivalent, frac)) {
                ++mismatches;
            }
        }
    }
    REQUIRE(mismatches == 0);
}

/// pos = 0 reads [-TapsBefore, TapsAfter] and pos = length - 1 + 0.999 reads
/// [length - 1 - TapsBefore, length - 1 + TapsAfter], so a buffer padded with exactly
/// GuardFrames on both sides contains every tap (checked against the allocation bounds by ASan).
template <class Interp>
void requireGuardedEndsStayInBounds(const Interp& interp)
{
    static_assert(Interp::TapsAfter == Interp::GuardFrames, "the guard must cover the trailing taps");
    static_assert(Interp::TapsBefore <= Interp::GuardFrames, "the guard must cover the leading taps");

    constexpr int kGuard = Interp::GuardFrames;
    constexpr int kLength = 64;
    const std::vector<float> storage =
        randomFrames(static_cast<std::size_t>(kLength + 2 * kGuard), 0x0BADC0DEULL);
    const float* frames = storage.data() + kGuard;

    REQUIRE(interp.read(frames, 0.0) == frames[0]);
    REQUIRE(interp.read(frames, static_cast<double>(kLength - 1)) == frames[kLength - 1]);

    double worst = 0.0;
    bool allFinite = true;
    for (int n = 0; n < kLength; ++n) {
        for (int j = 0; j < 8; ++j) {
            const double position = static_cast<double>(n) + static_cast<double>(j) * 0.124875;
            const double y = static_cast<double>(interp.read(frames, position));
            allFinite = allFinite && std::isfinite(y);
            worst = std::fmax(worst, std::fabs(y));
        }
    }
    // The very last legal position: floor is the last frame, so the read still touches only the
    // trailing guard.
    const double lastPosition = static_cast<double>(kLength - 1) + 0.999;
    const double lastValue = static_cast<double>(interp.read(frames, lastPosition));
    allFinite = allFinite && std::isfinite(lastValue);
    worst = std::fmax(worst, std::fabs(lastValue));

    REQUIRE(allFinite);
    // Every kernel here has an L1 norm well below 4 and the data is in [-1, 1).
    REQUIRE(worst <= 4.0);
}

}  // namespace

TEST_CASE("Interpolation policies expose the documented tap layout and guard frames")
{
    STATIC_REQUIRE(interp::Linear::Taps == 2);
    STATIC_REQUIRE(interp::Linear::TapsBefore == 0);
    STATIC_REQUIRE(interp::Linear::TapsAfter == 1);
    STATIC_REQUIRE(interp::Linear::GuardFrames == 1);

    STATIC_REQUIRE(interp::Hermite4::Taps == 4);
    STATIC_REQUIRE(interp::Hermite4::TapsBefore == 1);
    STATIC_REQUIRE(interp::Hermite4::TapsAfter == 2);
    STATIC_REQUIRE(interp::Hermite4::GuardFrames == 2);

    STATIC_REQUIRE(interp::Sinc8::Taps == 8);
    STATIC_REQUIRE(interp::Sinc8::TapsBefore == 3);
    STATIC_REQUIRE(interp::Sinc8::TapsAfter == 4);
    STATIC_REQUIRE(interp::Sinc8::GuardFrames == 4);

    STATIC_REQUIRE(interp::Sinc16::Taps == 16);
    STATIC_REQUIRE(interp::Sinc16::TapsBefore == 7);
    STATIC_REQUIRE(interp::Sinc16::TapsAfter == 8);
    STATIC_REQUIRE(interp::Sinc16::GuardFrames == 8);

    STATIC_REQUIRE(interp::kMaxGuardFrames == 8);
    STATIC_REQUIRE(interp::Sinc16::GuardFrames == interp::kMaxGuardFrames);

    // Every policy spans exactly Taps frames: TapsBefore + 1 + TapsAfter.
    STATIC_REQUIRE(interp::Linear::TapsBefore + 1 + interp::Linear::TapsAfter == interp::Linear::Taps);
    STATIC_REQUIRE(interp::Hermite4::TapsBefore + 1 + interp::Hermite4::TapsAfter ==
                   interp::Hermite4::Taps);
    STATIC_REQUIRE(interp::Sinc8::TapsBefore + 1 + interp::Sinc8::TapsAfter == interp::Sinc8::Taps);
    STATIC_REQUIRE(interp::Sinc16::TapsBefore + 1 + interp::Sinc16::TapsAfter == interp::Sinc16::Taps);

    // The sinc policies reference the table they were constructed from, never a copy of it.
    REQUIRE(&policies().sinc8Policy.table() == &policies().sinc8);
    REQUIRE(&policies().sinc16Policy.table() == &policies().sinc16);
    REQUIRE(policies().sinc8Policy.table().taps() == interp::Sinc8::Taps);
    REQUIRE(policies().sinc16Policy.table().taps() == interp::Sinc16::Taps);
}

TEST_CASE("Linear reproduces stored samples at integer positions")
{
    requireIntegerPositionsAreExact(policies().linear);
}

TEST_CASE("Hermite4 reproduces stored samples at integer positions")
{
    requireIntegerPositionsAreExact(policies().hermite);
}

TEST_CASE("Sinc8 reproduces stored samples at integer positions")
{
    requireIntegerPositionsAreExact(policies().sinc8Policy);
}

TEST_CASE("Sinc16 reproduces stored samples at integer positions")
{
    requireIntegerPositionsAreExact(policies().sinc16Policy);
}

TEST_CASE("Interpolation sine error stays under the documented ceilings from 0.05 to 0.50 Nyquist")
{
    requireSineCeilings(policies().linear, kLinearCeilings);
    requireSineCeilings(policies().hermite, kHermite4Ceilings);
    requireSineCeilings(policies().sinc8Policy, kSinc8Ceilings);
    requireSineCeilings(policies().sinc16Policy, kSinc16Ceilings);
}

TEST_CASE("Interpolation error at a quarter of Nyquist orders Sinc16 below Sinc8, Hermite4, Linear")
{
    constexpr double kQuarterNyquist = 0.25;
    const double linear = sineErrorAt(policies().linear, kQuarterNyquist);
    const double hermite = sineErrorAt(policies().hermite, kQuarterNyquist);
    const double sinc8 = sineErrorAt(policies().sinc8Policy, kQuarterNyquist);
    const double sinc16 = sineErrorAt(policies().sinc16Policy, kQuarterNyquist);
    INFO("linear " << linear << " hermite " << hermite << " sinc8 " << sinc8 << " sinc16 " << sinc16);
    REQUIRE(sinc16 < sinc8);
    REQUIRE(sinc8 < hermite);
    REQUIRE(hermite < linear);
}

TEST_CASE("Interpolation keeps full precision at read positions beyond 2^25")
{
    requireFarReadsKeepPrecision(policies().linear, kLinearCeilings);
    requireFarReadsKeepPrecision(policies().hermite, kHermite4Ceilings);
    requireFarReadsKeepPrecision(policies().sinc8Policy, kSinc8Ceilings);
    requireFarReadsKeepPrecision(policies().sinc16Policy, kSinc16Ceilings);
}

TEST_CASE("Sinc8 and Sinc16 pass DC through at unity gain")
{
    const std::vector<float> ones(128, 1.0f);
    double worst8 = 0.0;
    double worst16 = 0.0;
    for (int i = 0; i < 1024; ++i) {
        const double position = 32.0 + static_cast<double>(i) / 1024.0;
        worst8 = std::fmax(
            worst8,
            std::fabs(static_cast<double>(policies().sinc8Policy.read(ones.data(), position)) - 1.0));
        worst16 = std::fmax(
            worst16,
            std::fabs(static_cast<double>(policies().sinc16Policy.read(ones.data(), position)) - 1.0));
    }
    // The ring overload takes the fraction as a float and must stay unity even when it has
    // rounded to exactly 1.0f (which selects row R).
    for (int i = 0; i <= 1024; ++i) {
        const float frac = static_cast<float>(i) / 1024.0f;
        worst8 = std::fmax(
            worst8, std::fabs(static_cast<double>(
                                  policies().sinc8Policy.readWrapped(ones.data(), 127u, 40, frac)) -
                              1.0));
        worst16 = std::fmax(
            worst16, std::fabs(static_cast<double>(
                                   policies().sinc16Policy.readWrapped(ones.data(), 127u, 40, frac)) -
                               1.0));
    }
    INFO("sinc8 " << worst8 << " sinc16 " << worst16);
    // 3e-7 rather than 2e-7: this is exactly the float accumulation of one normalised sinc row,
    // the same quantity test_sinc_table.cpp bounds at 3e-7 ("every row sums to one"). Measured
    // 1.19e-7 (Sinc8) and 1.79e-7 (Sinc16) on MSVC/x64; at 2e-7 the Sinc16 case had 12 % of
    // headroom, which a platform whose sin/Bessel differ by an ulp could plausibly exhaust.
    // The two tests must agree, and the looser of the two is the defensible bound.
    REQUIRE(worst8 <= 3.0e-7);
    REQUIRE(worst16 <= 3.0e-7);
}

TEST_CASE("Sinc row blending is the linear mean of the two neighbouring phase rows")
{
    const std::vector<float> data = randomFrames(64, 0x5111C000ULL);
    const int oversample = policies().sinc16Policy.table().oversample();
    REQUIRE(oversample == policies().sinc8Policy.table().oversample());

    double worst8 = 0.0;
    double worst16 = 0.0;
    for (int p = 0; p < oversample; ++p) {
        const double lower = 32.0 + static_cast<double>(p) / static_cast<double>(oversample);
        const double upper = 32.0 + static_cast<double>(p + 1) / static_cast<double>(oversample);
        const double middle = 32.0 + (static_cast<double>(p) + 0.5) / static_cast<double>(oversample);

        const double a8 = static_cast<double>(policies().sinc8Policy.read(data.data(), lower));
        const double b8 = static_cast<double>(policies().sinc8Policy.read(data.data(), upper));
        const double m8 = static_cast<double>(policies().sinc8Policy.read(data.data(), middle));
        worst8 = std::fmax(worst8, std::fabs(m8 - 0.5 * (a8 + b8)));

        const double a16 = static_cast<double>(policies().sinc16Policy.read(data.data(), lower));
        const double b16 = static_cast<double>(policies().sinc16Policy.read(data.data(), upper));
        const double m16 = static_cast<double>(policies().sinc16Policy.read(data.data(), middle));
        worst16 = std::fmax(worst16, std::fabs(m16 - 0.5 * (a16 + b16)));
    }
    INFO("sinc8 " << worst8 << " sinc16 " << worst16);
    REQUIRE(worst8 <= 2.0e-6);
    REQUIRE(worst16 <= 2.0e-6);

    // A float fraction of exactly 1.0f selects row R (row 0 shifted one tap), which reproduces
    // the next stored sample instead of reading past the end of the table.
    const float nextSample = data[static_cast<std::size_t>(33)];
    REQUIRE(std::fabs(policies().sinc8Policy.readWrapped(data.data(), 63u, 32, 1.0f) - nextSample) <=
            1.0e-5f);
    REQUIRE(std::fabs(policies().sinc16Policy.readWrapped(data.data(), 63u, 32, 1.0f) - nextSample) <=
            1.0e-5f);

    const float justBelowOne = std::nextafter(1.0f, 0.0f);
    REQUIRE(std::fabs(policies().sinc8Policy.readWrapped(data.data(), 63u, 32, justBelowOne) -
                      nextSample) <= 1.0e-3f);
    REQUIRE(std::fabs(policies().sinc16Policy.readWrapped(data.data(), 63u, 32, justBelowOne) -
                      nextSample) <= 1.0e-3f);
}

TEST_CASE("Interpolation readWrapped treats negative and huge ring indices modularly")
{
    requireRingIndicesAreModular(policies().linear);
    requireRingIndicesAreModular(policies().hermite);
    requireRingIndicesAreModular(policies().sinc8Policy);
    requireRingIndicesAreModular(policies().sinc16Policy);
}

TEST_CASE("Interpolation reads at both ends of a buffer guarded by GuardFrames stay in bounds")
{
    requireGuardedEndsStayInBounds(policies().linear);
    requireGuardedEndsStayInBounds(policies().hermite);
    requireGuardedEndsStayInBounds(policies().sinc8Policy);
    requireGuardedEndsStayInBounds(policies().sinc16Policy);
}

TEST_CASE("Interpolation positions floor exactly like std::floor")
{
    using keel::dsp::fastFloor;

    REQUIRE(fastFloor(0.0) == 0);
    REQUIRE(fastFloor(-0.0) == 0);
    REQUIRE(fastFloor(1.0) == 1);
    REQUIRE(fastFloor(-1.0) == -1);
    REQUIRE(fastFloor(0.999999999) == 0);
    REQUIRE(fastFloor(-0.000000001) == -1);
    REQUIRE(fastFloor(-3.5) == -4);
    REQUIRE(fastFloor(1099511627776.5) == 1099511627776LL);    // 2^40 + 0.5
    REQUIRE(fastFloor(-1099511627776.5) == -1099511627777LL);  // -(2^40) - 0.5

    SplitMix64 rng(0xF100D123ULL);
    int mismatches = 0;
    for (int i = 0; i < 200000; ++i) {
        const std::uint64_t bits = rng.next();
        const double mantissa = static_cast<double>(bits >> 11) / 9007199254740992.0;  // [0, 1)
        const int exponent = static_cast<int>(bits & 0x3Fu) - 8;                       // -8 .. 55
        const double sign = ((bits >> 6) & 1u) != 0u ? -1.0 : 1.0;
        const double x = sign * std::ldexp(mantissa, exponent);
        if (fastFloor(x) != static_cast<std::int64_t>(std::floor(x))) {
            ++mismatches;
        }
    }
    REQUIRE(mismatches == 0);
}

TEST_CASE("Interpolation policy reads are real-time safe")
{
    if (!keel::base::guard::isCompiledIn()) {
        SKIP("allocation guard is compiled into Guarded test executables only");
    }
    SilentViolations silent;

    // Everything the loop touches is built before the scope opens.
    const std::vector<float> data = randomFrames(1024, 0x2AFE2AFEULL);
    const interp::Linear linear = policies().linear;
    const interp::Hermite4 hermite = policies().hermite;
    const interp::Sinc8 sinc8 = policies().sinc8Policy;
    const interp::Sinc16 sinc16 = policies().sinc16Policy;

    float sink = 0.0f;
    std::size_t violations = 0;
    {
        keel::testing::RealtimeProbe scope;
        for (int i = 0; i < 100000; ++i) {
            const double position = 64.0 + static_cast<double>(i % 512) * 0.7331;
            sink += linear.read(data.data(), position);
            sink += hermite.read(data.data(), position);
            sink += sinc8.read(data.data(), position);
            sink += sinc16.read(data.data(), position);
            const std::int64_t index = static_cast<std::int64_t>(i) - 100000;
            const float frac = static_cast<float>(i % 64) / 64.0f;
            sink += linear.readWrapped(data.data(), 1023u, index, frac);
            sink += hermite.readWrapped(data.data(), 1023u, index, frac);
            sink += sinc8.readWrapped(data.data(), 1023u, index, frac);
            sink += sinc16.readWrapped(data.data(), 1023u, index, frac);
            sink *= 0.5f;
        }
        violations = keel::testing::RealtimeProbe::violations();
    }
    REQUIRE(violations == 0);
    REQUIRE(std::isfinite(sink));
}
