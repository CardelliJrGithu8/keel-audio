#include <keel/dsp/rng.hpp>

#include <keel/testing/realtime_check.hpp>
#include <keel/base/rt_guard.hpp>
#include <keel/dsp/math.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

// PERSISTED FORMAT (keel/dsp/rng.hpp). The golden vectors below are the bit pattern every saved
// preset's and project's sound depends on. They were recomputed independently from the chain
// documented in rng.hpp -- h = mix64(seed ^ K); h = mix64(h ^ ((stream << 32) | purpose));
// h = mix64(h ^ sequence); mix64(h + K) -- and agree with the static_asserts in
// keel/dsp/src/rng.cpp. Nothing records which format a project was saved with, so changing any
// of them changes saved work with no way to tell; it is never a "fix".

namespace dsp = keel::dsp;
using keel::testing::RealtimeProbe;
using dsp::Pcg32;
using dsp::Rng;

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

/// Test-local deterministic bit source for the avalanche contexts. <random> distributions are
/// implementation defined and are forbidden in this repository's tests.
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

constexpr std::uint64_t kAllOnes64 = ~std::uint64_t{0};
constexpr std::uint32_t kAllOnes32 = ~std::uint32_t{0};

/// Output n of a fresh generator, counting from 0 (so n = 0 is the first next()).
[[nodiscard]] constexpr std::uint32_t pcg32Nth(std::uint64_t seed, std::uint64_t stream, int n) noexcept
{
    Pcg32 generator(seed, stream);
    std::uint32_t value = 0;
    for (int i = 0; i <= n; ++i) {
        value = generator.next();
    }
    return value;
}

/// jump(steps) followed by one next().
[[nodiscard]] constexpr std::uint32_t pcg32JumpThenNext(std::uint64_t seed, std::uint64_t stream,
                                                        std::uint64_t steps) noexcept
{
    Pcg32 generator(seed, stream);
    generator.jump(steps);
    return generator.next();
}

/// Mean Hamming distance between derive outputs when a single input bit is flipped, over
/// `contexts` pseudo-random (seed, stream, sequence, purpose) tuples.
enum class Field { Seed, Stream, Sequence, Purpose };

[[nodiscard]] double avalancheMean(Field field, int bit, int contexts, SplitMix64& rng) noexcept
{
    long long total = 0;
    for (int c = 0; c < contexts; ++c) {
        const std::uint64_t seed = rng.next();
        const auto stream = static_cast<std::uint32_t>(rng.next());
        const std::uint64_t sequence = rng.next();
        const auto purpose = static_cast<std::uint32_t>(rng.next());
        const std::uint64_t a = Rng::derive(seed, stream, sequence, purpose);
        std::uint64_t b = 0;
        switch (field) {
        case Field::Seed:
            b = Rng::derive(seed ^ (std::uint64_t{1} << bit), stream, sequence, purpose);
            break;
        case Field::Stream:
            b = Rng::derive(seed, stream ^ (std::uint32_t{1} << bit), sequence, purpose);
            break;
        case Field::Sequence:
            b = Rng::derive(seed, stream, sequence ^ (std::uint64_t{1} << bit), purpose);
            break;
        case Field::Purpose:
            b = Rng::derive(seed, stream, sequence, purpose ^ (std::uint32_t{1} << bit));
            break;
        }
        total += std::popcount(a ^ b);
    }
    return static_cast<double>(total) / static_cast<double>(contexts);
}

/// Pearson chi-square of 2e5 unit() values dropped into 256 equal bins. 255 degrees of
/// freedom, so the expected value is 255 and the ceiling of 330 is about 3.3 sigma.
[[nodiscard]] double unitChiSquare(std::uint64_t seed, std::uint32_t stream, std::uint32_t purpose) noexcept
{
    constexpr int kSamples = 200000;
    int bins[256] = {};
    for (int i = 0; i < kSamples; ++i) {
        const float u = Rng::unit(Rng::derive(seed, stream, static_cast<std::uint64_t>(i), purpose));
        int bin = static_cast<int>(u * 256.0f);
        bin = dsp::clamp(bin, 0, 255);
        ++bins[static_cast<std::size_t>(bin)];
    }
    const double expected = static_cast<double>(kSamples) / 256.0;
    double chi = 0.0;
    for (const int count : bins) {
        const double delta = static_cast<double>(count) - expected;
        chi += delta * delta / expected;
    }
    return chi;
}

}  // namespace

// ------------------------------------------------------------------------------------------
// Compile-time evaluation. derive/unit/bipolar/mix64/hashCombine and all of Pcg32 are
// constexpr; gaussian is not (it uses std::sqrt).
// ------------------------------------------------------------------------------------------

static_assert(dsp::mix64(0) == 0ull, "mix64 is the Stafford-13 finaliser; derive must never feed it 0");
static_assert(dsp::hashCombine(1, 2) == 0x72FDC7F1D738255Cull);
static_assert(dsp::kHashGamma == 0x9E3779B97F4A7C15ull);

static_assert(Rng::derive(0, 0, 0, 0) == 0x2CE809AE01CAB7D7ull);
static_assert(Rng::derive(1, 0, 0, 0) == 0x1EB51E50DC56952Aull);
static_assert(Rng::derive(0, 1, 0, 0) == 0x71BB814121CEFD66ull);
static_assert(Rng::derive(0, 0, 1, 0) == 0x26604C9094E1C653ull);
static_assert(Rng::derive(0, 0, 0, 1) == 0x6AD5FF626BAC2349ull);
static_assert(Rng::derive(0x123456789ABCDEF0ull, 7, 123456789, 3) == 0xC870AA3A10155023ull);
static_assert(Rng::derive(kAllOnes64, kAllOnes32, kAllOnes64, kAllOnes32) == 0x33E147F5C8656801ull);

static_assert(Rng::unit(0) == 0.0f);
static_assert(Rng::unit(kAllOnes64) == 1.0f - 0x1p-24f);
static_assert(Rng::bipolar(0) == -1.0f);
static_assert(Rng::bipolar(kAllOnes64) == 1.0f - 0x1p-24f);

static_assert(pcg32Nth(42, 54, 0) == 0xA15C02B7u);
static_assert(pcg32Nth(42, 54, 1) == 0x7B47F409u);
static_assert(pcg32Nth(42, 54, 2) == 0xBA1D3330u);
static_assert(pcg32Nth(42, 54, 3) == 0x83D2F293u);
static_assert(pcg32Nth(42, 54, 4) == 0xBFA4784Bu);
static_assert(pcg32Nth(42, 54, 5) == 0xCBED606Eu);
static_assert(pcg32JumpThenNext(42, 54, 0) == pcg32Nth(42, 54, 0));
static_assert(pcg32JumpThenNext(42, 54, 3) == pcg32Nth(42, 54, 3));
static_assert(Pcg32(42, 54).increment() == 109ull);  // (54 << 1) | 1

// ------------------------------------------------------------------------------------------
// Frozen format
// ------------------------------------------------------------------------------------------

TEST_CASE("Rng::derive reproduces the frozen golden vectors")
{
    // Preset-breaking if these change; see the file header.
    REQUIRE(Rng::derive(0, 0, 0, 0) == 0x2CE809AE01CAB7D7ull);
    REQUIRE(Rng::derive(1, 0, 0, 0) == 0x1EB51E50DC56952Aull);
    REQUIRE(Rng::derive(0, 1, 0, 0) == 0x71BB814121CEFD66ull);
    REQUIRE(Rng::derive(0, 0, 1, 0) == 0x26604C9094E1C653ull);
    REQUIRE(Rng::derive(0, 0, 0, 1) == 0x6AD5FF626BAC2349ull);
    REQUIRE(Rng::derive(0x123456789ABCDEF0ull, 7, 123456789, 3) == 0xC870AA3A10155023ull);
    REQUIRE(Rng::derive(kAllOnes64, kAllOnes32, kAllOnes64, kAllOnes32) == 0x33E147F5C8656801ull);

    // The derived value mappings of the first vector, also frozen.
    const std::uint64_t h = Rng::derive(0, 0, 0, 0);
    REQUIRE(std::fabs(static_cast<double>(Rng::unit(h)) - 0.175415576) <= 1.0e-8);
    REQUIRE(std::fabs(static_cast<double>(Rng::bipolar(h)) + 0.649168789) <= 1.0e-8);
    // gaussian uses fastLog2/fastCos rather than libm, so it is close to but not equal to the
    // double reference -0.265453440 (measured difference 4.2e-8).
    REQUIRE(std::fabs(static_cast<double>(Rng::gaussian(h)) + 0.265453440) <= 1.0e-3);

    // The four inputs are genuinely independent: no two of the five neighbours collide.
    const std::uint64_t all[] = {Rng::derive(0, 0, 0, 0), Rng::derive(1, 0, 0, 0), Rng::derive(0, 1, 0, 0),
                                 Rng::derive(0, 0, 1, 0), Rng::derive(0, 0, 0, 1)};
    for (std::size_t i = 0; i < std::size(all); ++i) {
        for (std::size_t j = i + 1; j < std::size(all); ++j) {
            REQUIRE(all[i] != all[j]);
        }
    }
}

TEST_CASE("mix64 and hashCombine are frozen and mix64 never maps a non-zero input to zero")
{
    REQUIRE(dsp::mix64(0) == 0ull);
    REQUIRE(dsp::hashCombine(1, 2) == 0x72FDC7F1D738255Cull);
    REQUIRE(dsp::hashCombine(2, 1) != dsp::hashCombine(1, 2));  // non-commutative

    // mix64 is a bijection: 200k consecutive inputs give 200k distinct outputs, none zero
    // (0 is the single fixed point and derive's constant xor keeps it out of reach).
    std::vector<std::uint64_t> mixed;
    mixed.reserve(200000);
    bool anyZero = false;
    for (std::uint64_t i = 1; i <= 200000; ++i) {
        const std::uint64_t m = dsp::mix64(i);
        if (m == 0ull) {
            anyZero = true;
        }
        mixed.push_back(m);
    }
    REQUIRE_FALSE(anyZero);
    std::sort(mixed.begin(), mixed.end());
    REQUIRE(std::adjacent_find(mixed.begin(), mixed.end()) == mixed.end());
}

TEST_CASE("rngFormatVersion pins the persisted randomness schema")
{
    REQUIRE(dsp::rngFormatVersion() == 1u);
}

// ------------------------------------------------------------------------------------------
// Statistical contract
// ------------------------------------------------------------------------------------------

TEST_CASE("Rng::derive is injective in the sequence number")
{
    // For a fixed (seed, stream, purpose) the map sequence -> hash must be a bijection, so no
    // two grains ever draw the same randomness.
    constexpr int kCount = 100000;
    std::vector<std::uint64_t> hashes;
    hashes.reserve(kCount);
    for (int i = 0; i < kCount; ++i) {
        hashes.push_back(Rng::derive(0xABCDEF0123456789ull, 9, static_cast<std::uint64_t>(i), 4));
    }
    std::sort(hashes.begin(), hashes.end());
    REQUIRE(std::adjacent_find(hashes.begin(), hashes.end()) == hashes.end());

    // The same sequence numbers under a different stream or purpose give a different set.
    REQUIRE(Rng::derive(0xABCDEF0123456789ull, 9, 17, 4) != Rng::derive(0xABCDEF0123456789ull, 10, 17, 4));
    REQUIRE(Rng::derive(0xABCDEF0123456789ull, 9, 17, 4) != Rng::derive(0xABCDEF0123456789ull, 9, 17, 5));
}

TEST_CASE("Rng::derive avalanches every input bit")
{
    // Flipping any single input bit must change about half of the 64 output bits. Measured
    // range over all fields: [31.59, 32.51].
    constexpr int kContexts = 400;
    SplitMix64 rng{0xABCDEFu};
    double lowest = 64.0;
    double highest = 0.0;
    const Field wideFields[] = {Field::Seed, Field::Sequence};
    for (int bit = 0; bit < 64; ++bit) {
        for (const Field field : wideFields) {
            const double mean = avalancheMean(field, bit, kContexts, rng);
            lowest = std::min(lowest, mean);
            highest = std::max(highest, mean);
        }
    }
    const Field narrowFields[] = {Field::Stream, Field::Purpose};
    for (int bit = 0; bit < 32; ++bit) {
        for (const Field field : narrowFields) {
            const double mean = avalancheMean(field, bit, kContexts, rng);
            lowest = std::min(lowest, mean);
            highest = std::max(highest, mean);
        }
    }
    REQUIRE(lowest >= 28.0);
    REQUIRE(highest <= 36.0);
}

TEST_CASE("Rng::unit and Rng::bipolar stay in range on exact multiples of 2^-24")
{
    REQUIRE(Rng::unit(0) == 0.0f);
    REQUIRE(Rng::unit(kAllOnes64) == 1.0f - 0x1p-24f);
    REQUIRE(Rng::bipolar(0) == -1.0f);
    REQUIRE(Rng::bipolar(kAllOnes64) == 1.0f - 0x1p-24f);
    // Only the top bits are read, so the low bits cannot move the result.
    REQUIRE(Rng::unit(0x00000000FFFFFFFFull) == 0.0f);
    REQUIRE(Rng::bipolar(0x0000007FFFFFFFFFull) == -1.0f);

    constexpr int kCount = 200000;
    bool unitInRange = true;
    bool bipolarInRange = true;
    bool unitQuantised = true;
    bool bipolarQuantised = true;
    for (int i = 0; i < kCount; ++i) {
        const std::uint64_t h = Rng::derive(0x5EEDu, 3, static_cast<std::uint64_t>(i), 11);
        const float u = Rng::unit(h);
        const float b = Rng::bipolar(h);
        if (!(u >= 0.0f && u < 1.0f)) {
            unitInRange = false;
        }
        if (!(b >= -1.0f && b <= 1.0f - 0x1p-24f)) {
            bipolarInRange = false;
        }
        // k * 2^-24 scaled by 2^24 is an exact integer (the multiply is a power of two).
        const float scaledUnit = u * 16777216.0f;
        if (scaledUnit != std::floor(scaledUnit)) {
            unitQuantised = false;
        }
        const float scaledBipolar = b * 16777216.0f;
        if (scaledBipolar != std::floor(scaledBipolar)) {
            bipolarQuantised = false;
        }
    }
    REQUIRE(unitInRange);
    REQUIRE(bipolarInRange);
    REQUIRE(unitQuantised);
    REQUIRE(bipolarQuantised);
}

TEST_CASE("Rng::unit is uniform across 256 bins")
{
    // 255 degrees of freedom: the expected chi-square is 255. Measured for these three fixed
    // contexts: 300.8, 253.9, 256.2.
    REQUIRE(unitChiSquare(0x5EEDu, 3, 11) < 330.0);
    REQUIRE(unitChiSquare(0x9E3779B97F4A7C15ull, 1, 2) < 330.0);
    REQUIRE(unitChiSquare(0xDEADBEEFu, 7, 0) < 330.0);
}

TEST_CASE("Rng::gaussian has zero mean, unit variance and a finite bound")
{
    // Box-Muller from two 24-bit fields; 1 - u1 lies in (0, 1], so |result| is bounded by
    // sqrt(2 * 24 * ln 2) = 5.768. Measured over the 2e5 samples below: mean -0.00083,
    // variance 1.00294, max |g| 4.41.
    constexpr int kCount = 200000;
    double sum = 0.0;
    double sumSquares = 0.0;
    double maxMagnitude = 0.0;
    bool allFinite = true;
    for (int i = 0; i < kCount; ++i) {
        const float g = Rng::gaussian(Rng::derive(0x5EEDu, 3, static_cast<std::uint64_t>(i), 11));
        if (!std::isfinite(g)) {
            allFinite = false;
        }
        const double value = static_cast<double>(g);
        sum += value;
        sumSquares += value * value;
        maxMagnitude = std::max(maxMagnitude, std::fabs(value));
    }
    const double mean = sum / static_cast<double>(kCount);
    const double variance = sumSquares / static_cast<double>(kCount) - mean * mean;
    REQUIRE(allFinite);
    REQUIRE(std::fabs(mean) < 0.01);
    REQUIRE(std::fabs(variance - 1.0) < 0.02);
    REQUIRE(maxMagnitude <= 5.8);

    // The extremes of the input domain are finite too: u1 = 0 gives r = 0, u1 at its maximum
    // gives the 5.768 bound.
    REQUIRE(std::isfinite(Rng::gaussian(0)));
    REQUIRE(Rng::gaussian(0) == 0.0f);
    REQUIRE(std::isfinite(Rng::gaussian(kAllOnes64)));
    REQUIRE(std::fabs(Rng::gaussian(kAllOnes64)) <= 5.8f);
    REQUIRE(std::isfinite(Rng::gaussian(0x8000000000000000ull)));
}

// ------------------------------------------------------------------------------------------
// Pcg32
// ------------------------------------------------------------------------------------------

TEST_CASE("Pcg32 reproduces the reference stream for seed 42 stream 54")
{
    // pcg32-demo reference output (PCG-XSH-RR 64/32, O'Neill).
    const std::uint32_t reference[] = {0xA15C02B7u, 0x7B47F409u, 0xBA1D3330u,
                                       0x83D2F293u, 0xBFA4784Bu, 0xCBED606Eu};
    Pcg32 generator(42, 54);
    for (const std::uint32_t expected : reference) {
        REQUIRE(generator.next() == expected);
    }
    REQUIRE(Pcg32(42, 54).increment() == 109ull);  // (stream << 1) | 1

    // unit() takes the top 24 bits and never reaches 1.
    Pcg32 uniform(42, 54);
    bool inRange = true;
    bool quantised = true;
    for (int i = 0; i < 200000; ++i) {
        const float u = uniform.unit();
        if (!(u >= 0.0f && u < 1.0f)) {
            inRange = false;
        }
        const float scaled = u * 16777216.0f;
        if (scaled != std::floor(scaled)) {
            quantised = false;
        }
    }
    REQUIRE(inRange);
    REQUIRE(quantised);
}

TEST_CASE("Pcg32::jump advances exactly like repeated next()")
{
    const std::uint64_t steps[] = {0, 1, 2, 3, 7, 1000, 123457};
    for (const std::uint64_t n : steps) {
        Pcg32 jumped(42, 54);
        jumped.jump(n);

        Pcg32 stepped(42, 54);
        std::uint32_t last = 0;
        for (std::uint64_t i = 0; i <= n; ++i) {
            last = stepped.next();
        }
        REQUIRE(jumped.next() == last);
        REQUIRE(jumped.state() == stepped.state());
    }

    // Large strides are O(log n), so a jump past 2^33 is cheap; the period is 2^64, so jumping
    // the complement returns to the original state exactly.
    const std::uint64_t forward = (std::uint64_t{1} << 33) + 5;
    Pcg32 generator(42, 54);
    const std::uint64_t start = generator.state();
    generator.jump(forward);
    REQUIRE(generator.state() != start);
    generator.jump(std::uint64_t{0} - forward);
    REQUIRE(generator.state() == start);
    REQUIRE(generator.next() == 0xA15C02B7u);

    // A jump of the full period is the identity.
    Pcg32 identity(7, 1);
    const std::uint64_t before = identity.state();
    identity.jump(0);
    REQUIRE(identity.state() == before);

    // Jumps compose.
    Pcg32 composed(99, 3);
    composed.jump(1000);
    composed.jump(24);
    Pcg32 direct(99, 3);
    direct.jump(1024);
    REQUIRE(composed.state() == direct.state());
    REQUIRE(composed.next() == direct.next());
}

TEST_CASE("Pcg32 streams from the same seed are independent")
{
    Pcg32 a(42, 54);
    Pcg32 b(42, 55);
    Pcg32 c(42, 0);
    int differencesAb = 0;
    int differencesAc = 0;
    for (int i = 0; i < 32; ++i) {
        const std::uint32_t va = a.next();
        if (va != b.next()) {
            ++differencesAb;
        }
        if (va != c.next()) {
            ++differencesAc;
        }
    }
    REQUIRE(differencesAb == 32);
    REQUIRE(differencesAc == 32);
    REQUIRE(Pcg32(42, 54).increment() != Pcg32(42, 55).increment());
    // Different seeds on one stream also diverge immediately.
    REQUIRE(Pcg32(42, 54).next() != Pcg32(43, 54).next());
}

// ------------------------------------------------------------------------------------------
// Real-time safety
// ------------------------------------------------------------------------------------------

TEST_CASE("Rng and Pcg32 entry points are real-time safe")
{
    SilentViolations silent;
    if (!keel::base::guard::isCompiledIn()) {
        SKIP("allocation guard is compiled into Guarded test executables only");
    }

    double checksum = 0.0;
    std::uint64_t mixed = 0;
    {
        keel::testing::RealtimeProbe scope;
        Pcg32 generator(0x5EEDu, 17);
        for (int i = 0; i < 100000; ++i) {
            const std::uint64_t h = Rng::derive(0x5EEDu, 3, static_cast<std::uint64_t>(i), 11);
            mixed ^= h;
            mixed = dsp::hashCombine(mixed, dsp::mix64(h));
            float acc = Rng::unit(h);
            acc += Rng::bipolar(h);
            acc += Rng::gaussian(h);
            acc += generator.unit();
            mixed ^= generator.next();
            checksum += static_cast<double>(acc) * 1.0e-6;
        }
        generator.jump(1234567891011ull);
        mixed ^= generator.next();
    }
    REQUIRE(keel::testing::RealtimeProbe::violations() == 0);
    REQUIRE(std::isfinite(checksum));
    REQUIRE(mixed != 0ull);
}

TEST_CASE("The allocation guard observes the rng translation unit")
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
