#include <keel/dsp/delay_line.hpp>

#include <keel/testing/realtime_check.hpp>
#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/dsp/types.hpp>
#include <keel/base/rt_guard.hpp>
#include <keel/dsp/interpolation.hpp>
#include <keel/dsp/math.hpp>
#include <keel/dsp/sinc_table.hpp>

#include <catch2/catch_template_test_macros.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <tuple>
#include <vector>

using keel::testing::RealtimeProbe;
using keel::dsp::DelayLine;
using keel::dsp::SincTable;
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
};

/// Sinc kernels built once per test binary, outside any keel::testing::RealtimeProbe.
struct Tables {
    explicit Tables(const keel::base::NonRealtime& nrt) : sinc8(nrt, 8), sinc16(nrt, 16) {}
    SincTable sinc8;
    SincTable sinc16;
};

const Tables& tables()
{
    static const Tables instance{keel::base::NonRealtime{}};
    return instance;
}

/// Per-policy test data: how to build the policy instance (the sinc ones need a table) and the
/// documented maximum interpolation error at 0.05 of Nyquist (sinc_table.h; the measured values
/// multiplied by ~1.5 to leave room for float rounding).
template <class Interp>
struct Policy;

template <>
struct Policy<interp::Linear> {
    [[nodiscard]] static interp::Linear make() { return interp::Linear{}; }
    static constexpr double kSineCeiling = 4.6e-3;
    static constexpr double kRampTolerance = 1.0e-4;
};

template <>
struct Policy<interp::Hermite4> {
    [[nodiscard]] static interp::Hermite4 make() { return interp::Hermite4{}; }
    static constexpr double kSineCeiling = 1.0e-4;
    static constexpr double kRampTolerance = 1.0e-4;
};

template <>
struct Policy<interp::Sinc8> {
    [[nodiscard]] static interp::Sinc8 make() { return interp::Sinc8{tables().sinc8}; }
    static constexpr double kSineCeiling = 1.0e-3;
    static constexpr double kRampTolerance = 5.0e-3;
};

template <>
struct Policy<interp::Sinc16> {
    [[nodiscard]] static interp::Sinc16 make() { return interp::Sinc16{tables().sinc16}; }
    static constexpr double kSineCeiling = 5.0e-5;
    static constexpr double kRampTolerance = 5.0e-3;
};

using Policies = std::tuple<interp::Linear, interp::Hermite4, interp::Sinc8, interp::Sinc16>;

constexpr double kSampleRate = 48000.0;
constexpr double kSineHz = 1000.0;  ///< 0.042 of Nyquist, inside the tabulated 0.05 column

/// The analytic signal the fractional tests compare against: the sine that was written, sampled
/// at an arbitrary (fractional) absolute frame.
[[nodiscard]] double sineAt(double frame)
{
    return std::sin(keel::dsp::kTwoPiD * kSineHz * frame / kSampleRate);
}

/// The analytic ramp used by the direction test; strictly increasing, exactly representable.
[[nodiscard]] double rampAt(double frame)
{
    return 1.0 + frame * 0.5;
}

}  // namespace

TEST_CASE("DelayLine::allocate rounds the capacity up to a power of two", "[delayline]")
{
    const keel::base::NonRealtime nrt;
    // capacity = nextPowerOfTwo(maxDelayFrames + 1 + TapsBefore + TapsAfter), minimum 16.
    DelayLine<interp::Hermite4> hermite;
    REQUIRE(hermite.capacity() == 0);
    REQUIRE(hermite.allocate(nrt, 100).ok());  // 100 + 1 + 1 + 2 = 104 -> 128
    REQUIRE(hermite.capacity() == 128);
    REQUIRE(hermite.minDelay() == 2.0);
    REQUIRE(hermite.maxDelay() == 126.0);
    REQUIRE(hermite.footprintBytes() >= 128 * sizeof(float));

    DelayLine<interp::Linear> linear;
    REQUIRE(linear.allocate(nrt, 100).ok());  // 100 + 1 + 0 + 1 = 102 -> 128
    REQUIRE(linear.capacity() == 128);
    REQUIRE(linear.minDelay() == 1.0);
    REQUIRE(linear.maxDelay() == 127.0);

    DelayLine<interp::Sinc8> sinc8{Policy<interp::Sinc8>::make()};
    REQUIRE(sinc8.allocate(nrt, 100).ok());  // 100 + 1 + 3 + 4 = 108 -> 128
    REQUIRE(sinc8.capacity() == 128);
    REQUIRE(sinc8.minDelay() == 4.0);
    REQUIRE(sinc8.maxDelay() == 124.0);

    DelayLine<interp::Sinc16> sinc16{Policy<interp::Sinc16>::make()};
    REQUIRE(sinc16.allocate(nrt, 100).ok());  // 100 + 1 + 7 + 8 = 116 -> 128
    REQUIRE(sinc16.capacity() == 128);
    REQUIRE(sinc16.minDelay() == 8.0);
    REQUIRE(sinc16.maxDelay() == 120.0);

    // The requested delay is reachable for every policy, which is the point of the padding.
    REQUIRE(hermite.maxDelay() >= 100.0);
    REQUIRE(sinc16.maxDelay() >= 100.0);

    // Minimum capacity 16 however small the request; Sinc16 needs 17 slots and gets 32.
    DelayLine<interp::Linear> tiny;
    REQUIRE(tiny.allocate(nrt, 1).ok());
    REQUIRE(tiny.capacity() == 16);
    DelayLine<interp::Sinc16> tinySinc{Policy<interp::Sinc16>::make()};
    REQUIRE(tinySinc.allocate(nrt, 1).ok());  // 1 + 1 + 7 + 8 = 17 -> 32
    REQUIRE(tinySinc.capacity() == 32);

    // Re-allocating resizes and rewinds the line.
    DelayLine<interp::Linear> resized;
    REQUIRE(resized.allocate(nrt, 1000).ok());  // 1002 -> 1024
    REQUIRE(resized.capacity() == 1024);
    resized.write(1.0f);
    REQUIRE(resized.allocate(nrt, 1024).ok());  // 1026 -> 2048
    REQUIRE(resized.capacity() == 2048);
    REQUIRE(resized.headForTest() == std::uint64_t{0});
    REQUIRE(resized.read(64.0) == 0.0f);
}

TEST_CASE("DelayLine::allocate rejects non-positive and oversized requests", "[delayline]")
{
    const keel::base::NonRealtime nrt;
    DelayLine<interp::Hermite4> line;

    const keel::base::Status zero = line.allocate(nrt, 0);
    REQUIRE_FALSE(zero.ok());
    REQUIRE(zero.error().is(keel::base::BaseError::InvalidArgument));

    const keel::base::Status negative = line.allocate(nrt, -1);
    REQUIRE_FALSE(negative.ok());
    REQUIRE(negative.error().is(keel::base::BaseError::InvalidArgument));

    // A request whose rounded capacity would exceed kMaxCapacity is refused rather than handed
    // to the allocator (a failed allocation cannot be reported: the framework has no exceptions).
    const keel::base::Status huge = line.allocate(nrt, 2000000000);
    REQUIRE_FALSE(huge.ok());
    REQUIRE(huge.error().is(keel::base::BaseError::Capacity));

    // Every failure leaves the line exactly as it was.
    REQUIRE(line.capacity() == 0);
    REQUIRE(line.footprintBytes() == std::size_t{0});
}

TEST_CASE("DelayLine::allocate violates under keel::testing::RealtimeProbe while write and read do not",
          "[delayline][rt]")
{
    const keel::base::NonRealtime nrt;
    if (!keel::base::guard::isCompiledIn()) {
        SKIP("allocation guard is compiled into Guarded test executables only");
    }
    SilentViolations silent;

    DelayLine<interp::Hermite4> line;
    bool allocated = false;
    std::size_t allocateViolations = 0;
    {
        keel::testing::RealtimeProbe scope;
        allocated = line.allocate(nrt, 256).ok();  // the only allocating member
        allocateViolations = keel::testing::RealtimeProbe::violations();
    }
    REQUIRE(allocated);
    REQUIRE(allocateViolations > 0);

    keel::testing::RealtimeProbe::reset();
    float sink = 0.0f;
    std::size_t hotViolations = 0;
    {
        keel::testing::RealtimeProbe scope;
        for (int i = 0; i < 20000; ++i) {
            line.write(static_cast<float>(i % 97) * 0.01f);
            sink += line.read(2.0 + static_cast<double>(i % 200) * 0.5);
        }
        line.clear();
        sink += static_cast<float>(line.minDelay() + line.maxDelay());
        sink += static_cast<float>(line.capacity());
        hotViolations = keel::testing::RealtimeProbe::violations();
    }
    REQUIRE(hotViolations == 0);
    REQUIRE(std::isfinite(sink));
}

TEMPLATE_LIST_TEST_CASE("DelayLine reproduces integer delays bit-exactly across ring wraps",
                        "[delayline]", Policies)
{
    const keel::base::NonRealtime nrt;
    DelayLine<TestType> line{Policy<TestType>::make()};
    REQUIRE(line.allocate(nrt, 1000).ok());
    REQUIRE(line.capacity() == 1024);

    // Four full wraps of the ring, so every read below crosses the modular boundary.
    constexpr int kWrites = 4096;
    std::vector<float> written(static_cast<std::size_t>(kWrites));
    for (int i = 0; i < kWrites; ++i) {
        written[static_cast<std::size_t>(i)] = static_cast<float>(i) * 0.25f;
        line.write(written[static_cast<std::size_t>(i)]);
    }
    REQUIRE(line.headForTest() == static_cast<std::uint64_t>(kWrites));

    const int lowest = static_cast<int>(line.minDelay());
    const int highest = static_cast<int>(line.maxDelay());
    REQUIRE(highest - lowest > 1000);

    int firstBad = -1;
    for (int d = lowest; d <= highest && firstBad < 0; ++d) {
        // read(d) is the sample written d writes ago: written[kWrites - 1 - d].
        if (line.read(static_cast<double>(d)) != written[static_cast<std::size_t>(kWrites - 1 - d)]) {
            firstBad = d;
        }
    }
    INFO("first integer delay that did not reproduce its sample: " << firstBad);
    REQUIRE(firstBad == -1);
}

TEMPLATE_LIST_TEST_CASE("DelayLine interpolates fractional delays within the policy's error ceiling",
                        "[delayline]", Policies)
{
    const keel::base::NonRealtime nrt;
    DelayLine<TestType> line{Policy<TestType>::make()};
    REQUIRE(line.allocate(nrt, 64).ok());
    REQUIRE(line.capacity() == 128);

    constexpr int kWrites = 512;  // four wraps of the 128-frame ring
    for (int i = 0; i < kWrites; ++i) {
        line.write(static_cast<float>(sineAt(static_cast<double>(i))));
    }
    const double newest = static_cast<double>(kWrites - 1);

    double worst = 0.0;
    double worstAt = 0.0;
    for (int k = 0; k <= 32; ++k) {  // 37.25 .. 37.75 in steps of 1/64
        const double delay = 37.25 + static_cast<double>(k) / 64.0;
        const double absError =
            std::fabs(static_cast<double>(line.read(delay)) - sineAt(newest - delay));
        if (absError > worst) {
            worst = absError;
            worstAt = delay;
        }
    }
    INFO("worst error " << worst << " at delay " << worstAt << ", ceiling "
                        << Policy<TestType>::kSineCeiling);
    REQUIRE(worst <= Policy<TestType>::kSineCeiling);
}

TEMPLATE_LIST_TEST_CASE("DelayLine moves the read position backwards as the delay grows",
                        "[delayline]", Policies)
{
    const keel::base::NonRealtime nrt;
    // Regression guard for the fraction's direction: putting the fractional part on the wrong
    // side of the integer tap makes read(d) advance *towards* the newest sample, which a sine
    // test only exposes as a large error. On a ramp it is unmistakable.
    DelayLine<TestType> line{Policy<TestType>::make()};
    REQUIRE(line.allocate(nrt, 200).ok());

    constexpr int kWrites = 600;  // wraps the 256-frame ring twice
    for (int i = 0; i < kWrites; ++i) {
        line.write(static_cast<float>(rampAt(static_cast<double>(i))));
    }
    const double newest = static_cast<double>(kWrites - 1);

    // A half-frame delay lands strictly between the two integer delays around it.
    const float atForty = line.read(40.0);
    const float atHalf = line.read(40.5);
    const float atFortyOne = line.read(41.0);
    REQUIRE(atForty == static_cast<float>(rampAt(newest - 40.0)));
    REQUIRE(atFortyOne == static_cast<float>(rampAt(newest - 41.0)));
    REQUIRE(atHalf < atForty);
    REQUIRE(atHalf > atFortyOne);

    // Over a fine sweep the read is strictly monotonic and tracks the analytic ramp.
    double worst = 0.0;
    int nonMonotonic = 0;
    float previous = line.read(40.0);
    for (int k = 1; k <= 512; ++k) {  // 40 .. 48 in steps of 1/64
        const double delay = 40.0 + static_cast<double>(k) / 64.0;
        const float value = line.read(delay);
        if (!(value < previous)) {
            ++nonMonotonic;
        }
        previous = value;
        worst = std::fmax(worst, std::fabs(static_cast<double>(value) - rampAt(newest - delay)));
    }
    INFO("worst ramp error " << worst << ", non-monotonic steps " << nonMonotonic);
    REQUIRE(nonMonotonic == 0);
    REQUIRE(worst <= Policy<TestType>::kRampTolerance);
}

TEMPLATE_LIST_TEST_CASE("DelayLine clamps delays to the minDelay..maxDelay range", "[delayline]", Policies)
{
    const keel::base::NonRealtime nrt;
    DelayLine<TestType> line{Policy<TestType>::make()};
    REQUIRE(line.allocate(nrt, 100).ok());
    REQUIRE(line.capacity() == 128);
    for (int i = 0; i < 300; ++i) {
        line.write(static_cast<float>(rampAt(static_cast<double>(i))));
    }

    const float atMin = line.read(line.minDelay());
    const float atMax = line.read(line.maxDelay());
    REQUIRE(atMin != atMax);

    // Below minDelay the upper taps would be slots the ring has not written yet, so the delay
    // is clamped; the result is bit-identical to reading at minDelay.
    REQUIRE(line.read(line.minDelay() - 0.25) == atMin);
    REQUIRE(line.read(line.minDelay() - 1.0) == atMin);
    REQUIRE(line.read(0.0) == atMin);
    REQUIRE(line.read(-1000.0) == atMin);

    // Above maxDelay the lowest tap would be older than the ring holds.
    REQUIRE(line.read(line.maxDelay() + 0.25) == atMax);
    REQUIRE(line.read(line.maxDelay() + 1.0) == atMax);
    REQUIRE(line.read(1.0e9) == atMax);

    // Everything in between is untouched by the clamp.
    REQUIRE(line.read(line.minDelay()) == atMin);
    REQUIRE(line.read(line.maxDelay()) == atMax);
}

TEMPLATE_LIST_TEST_CASE("DelayLine reads zero before any write and after clear", "[delayline]",
                        Policies)
{
    const keel::base::NonRealtime nrt;
    DelayLine<TestType> line{Policy<TestType>::make()};
    REQUIRE(line.allocate(nrt, 100).ok());
    REQUIRE(line.headForTest() == std::uint64_t{0});

    bool zeroBeforeWrites = true;
    for (double delay = line.minDelay(); delay <= line.maxDelay(); delay += 0.25) {
        zeroBeforeWrites = zeroBeforeWrites && (line.read(delay) == 0.0f);
    }
    REQUIRE(zeroBeforeWrites);

    for (int i = 0; i < 500; ++i) {
        line.write(1.0f + static_cast<float>(i));
    }
    REQUIRE(line.read(line.minDelay()) != 0.0f);

    line.clear();
    REQUIRE(line.headForTest() == std::uint64_t{0});
    bool zeroAfterClear = true;
    for (double delay = line.minDelay(); delay <= line.maxDelay(); delay += 0.25) {
        zeroAfterClear = zeroAfterClear && (line.read(delay) == 0.0f);
    }
    REQUIRE(zeroAfterClear);
    REQUIRE(line.capacity() == 128);  // clear() keeps the allocation
}

TEMPLATE_LIST_TEST_CASE("DelayLine integer reads stay exact across the 2^32 and 2^64 head wraps",
                        "[delayline]", Policies)
{
    const keel::base::NonRealtime nrt;
    constexpr int kWrites = 20;
    const std::uint64_t starts[2] = {(std::uint64_t{1} << 32) - std::uint64_t{5},
                                     ~std::uint64_t{0} - std::uint64_t{4}};

    for (const std::uint64_t start : starts) {
        DelayLine<TestType> line{Policy<TestType>::make()};
        REQUIRE(line.allocate(nrt, 100).ok());
        line.seekHeadForTest(start);  // the ring is still zeroed by allocate()

        std::vector<float> written(static_cast<std::size_t>(kWrites));
        for (int i = 0; i < kWrites; ++i) {
            written[static_cast<std::size_t>(i)] = 1.0f + static_cast<float>(i);
            line.write(written[static_cast<std::size_t>(i)]);
        }
        // The head arithmetic is modular, so 2^64 - 5 plus 20 writes lands on 15.
        REQUIRE(line.headForTest() == start + static_cast<std::uint64_t>(kWrites));

        int firstBad = -1;
        for (int d = static_cast<int>(line.minDelay()); d <= kWrites - 1 && firstBad < 0; ++d) {
            if (line.read(static_cast<double>(d)) != written[static_cast<std::size_t>(kWrites - 1 - d)]) {
                firstBad = d;
            }
        }
        INFO("head start " << start << ": first bad delay " << firstBad);
        REQUIRE(firstBad == -1);
    }

    // Both wraps really were crossed.
    REQUIRE(starts[0] + static_cast<std::uint64_t>(kWrites) > (std::uint64_t{1} << 32));
    REQUIRE(starts[1] + static_cast<std::uint64_t>(kWrites) == std::uint64_t{15});
}

TEMPLATE_LIST_TEST_CASE("DelayLine write, read and clear are real-time safe for every policy",
                        "[delayline][rt]", Policies)
{
    const keel::base::NonRealtime nrt;
    if (!keel::base::guard::isCompiledIn()) {
        SKIP("allocation guard is compiled into Guarded test executables only");
    }
    SilentViolations silent;

    DelayLine<TestType> line{Policy<TestType>::make()};
    REQUIRE(line.allocate(nrt, 512).ok());  // 1024-frame ring for every policy
    REQUIRE(line.capacity() == 1024);

    float sink = 0.0f;
    std::size_t violations = 0;
    {
        keel::testing::RealtimeProbe scope;
        for (int i = 0; i < 20000; ++i) {
            line.write(static_cast<float>(i % 251) * 0.01f);
            // Sweeps [8, 264], inside [minDelay, maxDelay] for every policy, and also probes
            // the clamp on both sides.
            sink += line.read(8.0 + static_cast<double>(i % 4096) * 0.0625);
            sink += line.read(-1.0);
            sink += line.read(4096.0);
        }
        line.clear();
        violations = keel::testing::RealtimeProbe::violations();
    }
    REQUIRE(violations == 0);
    REQUIRE(std::isfinite(sink));
    REQUIRE(line.headForTest() == std::uint64_t{0});
}

// The forms without a token are deprecated for one release (docs/SDK.md §5); this test is their only caller.
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#elif defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
TEST_CASE("DelayLine::allocate without a token, deprecated, behaves as the token form", "[delayline]")
{
    const keel::base::NonRealtime nrt;
    DelayLine<interp::Hermite4> current;
    DelayLine<interp::Hermite4> deprecated;
    REQUIRE(current.allocate(nrt, 100).ok());
    REQUIRE(deprecated.allocate(100).ok());
    REQUIRE(deprecated.capacity() == current.capacity());
    REQUIRE(!deprecated.allocate(0).ok());
    REQUIRE(deprecated.capacity() == current.capacity());
    for (int i = 0; i < 300; ++i) {
        const float x = static_cast<float>(i % 13) * 0.25f;
        current.write(x);
        deprecated.write(x);
        REQUIRE(deprecated.read(37.5) == current.read(37.5));
    }
}
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif
