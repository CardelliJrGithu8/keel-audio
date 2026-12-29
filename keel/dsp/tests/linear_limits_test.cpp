#include <keel/dsp/delay_line.hpp>
#include <keel/dsp/interpolation.hpp>
#include <keel/rt/denormals.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include "linear_limits_vectors.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cfenv>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>

using namespace keel;
namespace {
constexpr float maxFloat = std::numeric_limits<float>::max();
std::uint32_t bits(float x) noexcept { return std::bit_cast<std::uint32_t>(x); }
float sample(std::uint32_t x) noexcept { return std::bit_cast<float>(x); }
std::uint32_t ordered(float x) noexcept {
    const auto value = bits(x);
    return (value >> 31) != 0 ? ~value : value | 0x80000000u;
}
std::uint64_t ulps(float a, float b) noexcept {
    const std::uint64_t x = ordered(a), y = ordered(b);
    return x > y ? x - y : y - x;
}
// Keep runtime arithmetic out of the fixture's constant-folding path.
KEEL_NOINLINE float wrapped(const float* data, float frac) noexcept KEEL_RT {
    return dsp::interp::Linear{}.readWrapped(data, 1, std::int64_t{0}, frac);
}
KEEL_NOINLINE float direct(const float* data, double position) noexcept KEEL_RT {
    return dsp::interp::Linear{}.read(data, position);
}
KEEL_NOINLINE float absolute(const float* data, double position) noexcept KEEL_RT {
    return dsp::interp::Linear{}.readWrapped(data, 1, position);
}
KEEL_NOINLINE float indexed(const float* data, std::int64_t index, float frac) noexcept KEEL_RT {
    return dsp::interp::Linear{}.readWrapped(data, 1, index, frac);
}
KEEL_NOINLINE float legacy(const float* data, float fraction) noexcept {
    return data[0] + fraction * (data[1] - data[0]);
}
} // namespace

KEEL_TEST(dsp_linear_limits_endpoints_are_bit_exact_with_extreme_or_unused_nonfinite_peer) {
    rt::DenormalsPreserved preserve;
    const std::array values = {0.0f, -0.0f, maxFloat, -maxFloat, 0.75f * maxFloat,
        -0.75f * maxFloat, 1.0f, -1.0f, std::numeric_limits<float>::min(),
        -std::numeric_limits<float>::min(), sample(1), sample(0x80000001u)};
    const std::array peers = {maxFloat, -maxFloat, std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()};
    for (const float value : values) {
        for (const float peer : peers) {
            const std::array pair = {value, peer};
            for (const float zero : {0.0f, -0.0f}) {
                KEEL_CHECK_EQ(bits(direct(pair.data(), static_cast<double>(zero))), bits(value));
                KEEL_CHECK_EQ(bits(wrapped(pair.data(), zero)), bits(value));
                KEEL_CHECK_EQ(bits(absolute(pair.data(), static_cast<double>(zero))), bits(value));
            }
            const std::array reversed = {peer, value};
            KEEL_CHECK_EQ(bits(wrapped(reversed.data(), 1.0f)), bits(value));
        }
    }
    const std::array pair = {-maxFloat, maxFloat};
    for (const auto index : {std::numeric_limits<std::int64_t>::min(),
             std::numeric_limits<std::int64_t>::max(), -(std::int64_t{1} << 40),
             (std::int64_t{1} << 40), std::int64_t{-1}}) {
        const auto at = static_cast<std::size_t>(static_cast<std::uint64_t>(index) & 1u);
        KEEL_CHECK_EQ(bits(indexed(pair.data(), index, 0.0f)), bits(pair[at]));
        KEEL_CHECK_EQ(bits(indexed(pair.data(), index, 1.0f)), bits(pair[at ^ 1u]));
    }
    const std::array guarded = {7.0f, -maxFloat, maxFloat, -3.0f};
    KEEL_CHECK_EQ(bits(direct(guarded.data() + 1, std::nextafter(1.0, 0.0))), bits(maxFloat));
    KEEL_CHECK_EQ(bits(direct(guarded.data() + 1, -1e-20)), bits(-maxFloat));
    KEEL_CHECK_EQ(bits(absolute(pair.data(), std::nextafter(1.0, 0.0))), bits(maxFloat));
    KEEL_CHECK_EQ(bits(absolute(pair.data(), -1e-20)), bits(-maxFloat));
}

KEEL_TEST(dsp_linear_limits_extreme_interiors_match_independent_rational_controls) {
    rt::DenormalsPreserved preserve;
    for (const auto& control : linear_limits_oracle::cases) {
        const std::array pair = {sample(control.a), sample(control.b)};
        const float fraction = sample(control.fraction), expected = sample(control.expected);
        const std::array output = {wrapped(pair.data(), fraction),
            direct(pair.data(), static_cast<double>(fraction)),
            absolute(pair.data(), static_cast<double>(fraction))};
        for (const float result : output) {
            KEEL_CHECK(std::isfinite(result));
            KEEL_CHECK(result >= std::min(pair[0], pair[1]));
            KEEL_CHECK(result <= std::max(pair[0], pair[1]));
            KEEL_CHECK(ulps(result, expected) <= 1);
        }
    }
    const float half = 0.5f * maxFloat;
    for (const float magnitude : {std::nextafter(half, 0.0f), half,
             std::nextafter(half, maxFloat), 0.75f * maxFloat, maxFloat}) {
        for (const float direction : {1.0f, -1.0f}) {
            const std::array pair = {direction * magnitude, -direction * magnitude};
            // Independent dyadic identities, without the implementation's weighted expression.
            KEEL_CHECK_EQ(wrapped(pair.data(), 0.25f), 0.5f * pair[0]);
            KEEL_CHECK_EQ(wrapped(pair.data(), 0.5f), 0.0f);
            const float threeQuarters = wrapped(pair.data(), 0.75f);
            if (magnitude > half) {
                KEEL_CHECK_EQ(threeQuarters, -0.5f * pair[0]);
            } else {
                // This boundary intentionally retains legacy rounding, rather than imposing
                // the widened path's accuracy checks on arithmetic that did not change.
                KEEL_CHECK_EQ(bits(threeQuarters), bits(legacy(pair.data(), 0.75f)));
            }
        }
    }
}

KEEL_TEST(dsp_linear_limits_ordinary_interior_bits_match_legacy_expression) {
    std::uint32_t seed = 0x4c494e45u;
    const auto next = [&]() { seed = seed * 1664525u + 1013904223u; return seed; };
    for (std::uint32_t i = 0; i < 16384; ++i) {
        const std::array pair = {static_cast<float>(next() & 0xffffffu) / 8388608.0f - 1.0f,
            static_cast<float>(next() & 0xffffffu) / 8388608.0f - 1.0f};
        const float fraction = static_cast<float>(1u + next() % 8388606u) / 8388608.0f;
        const float expected = legacy(pair.data(), fraction);
        KEEL_CHECK_EQ(bits(wrapped(pair.data(), fraction)), bits(expected));
        KEEL_CHECK_EQ(bits(direct(pair.data(), static_cast<double>(fraction))), bits(expected));
        KEEL_CHECK_EQ(bits(absolute(pair.data(), static_cast<double>(fraction))), bits(expected));
    }
}

KEEL_TEST(dsp_linear_limits_invalid_domains_retain_legacy_interior_arithmetic) {
    const float infinity = std::numeric_limits<float>::infinity();
    const float nan = std::numeric_limits<float>::quiet_NaN();
    for (const auto pair : {std::array{maxFloat, -maxFloat}, std::array{1.0f, -1.0f},
             std::array{infinity, 1.0f}, std::array{-infinity, infinity}, std::array{nan, 2.0f}}) {
        for (const float fraction : {-0.25f, 1.25f, infinity, nan, 0.25f, 0.5f}) {
            if (std::isfinite(pair[0]) && std::isfinite(pair[1]) && fraction > 0 && fraction < 1) {
                continue;
            }
            const float expected = legacy(pair.data(), fraction);
            const float result = wrapped(pair.data(), fraction);
            if (std::isnan(expected)) {
                KEEL_CHECK(std::isnan(result));
            } else {
                KEEL_CHECK_EQ(bits(result), bits(expected));
            }
        }
    }
}

KEEL_TEST(dsp_linear_limits_safe_reads_do_not_raise_invalid_or_overflow_and_are_realtime) {
    const std::array pair = {0.75f * maxFloat, -0.75f * maxFloat};
    for (const float fraction : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f}) {
        KEEL_REQUIRE(std::feclearexcept(FE_ALL_EXCEPT) == 0);
        const float result = wrapped(pair.data(), fraction);
        const int raised = std::fetestexcept(FE_INVALID | FE_OVERFLOW);
        KEEL_CHECK_EQ(raised, 0);
        KEEL_CHECK(std::isfinite(result));
    }
    float output = 0;
    KEEL_CHECK_REALTIME_SAFE("Linear endpoints and widened extremes", [&]() noexcept {
        for (const float fraction : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f}) {
            output = wrapped(pair.data(), fraction);
        }
    });
    KEEL_CHECK_EQ(bits(output), bits(pair[1]));
}

KEEL_TEST(dsp_linear_limits_actual_delay_line_reads_are_exact_and_partition_independent) {
    const base::NonRealtime nrt;
    dsp::DelayLine<dsp::interp::Linear> line;
    KEEL_REQUIRE(line.allocate(nrt, 32).ok());
    std::array<float, 512> input{};
    for (std::size_t i = 0; i < input.size(); ++i) {
        const float magnitude = (i % 11 == 0) ? 1.0f : 0.75f * maxFloat;
        input[i] = (i & 1u) == 0 ? magnitude : -magnitude;
    }
    input[23] = -0.0f;
    std::array<float, 512> reference{};
    for (const auto plan : {std::array<std::uint32_t, 7>{1, 1, 1, 1, 1, 1, 1},
             std::array<std::uint32_t, 7>{7, 7, 7, 7, 7, 7, 7},
             std::array<std::uint32_t, 7>{64, 64, 64, 64, 64, 64, 64},
             std::array<std::uint32_t, 7>{512, 512, 512, 512, 512, 512, 512},
             std::array<std::uint32_t, 7>{0, 3, 0, 17, 127, 0, 2}}) {
        line.clear();
        std::size_t at = 0, turn = 0;
        while (at < input.size()) {
            const std::size_t count = std::min<std::size_t>(plan[turn++ % plan.size()], input.size() - at);
            for (std::size_t j = 0; j < count; ++j) {
                const std::size_t frame = at + j;
                line.write(input[frame]);
                for (const std::size_t delay : {1u, 2u, 17u}) {
                    const float expected = frame >= delay ? input[frame - delay] : 0.0f;
                    KEEL_CHECK_EQ(bits(line.read(static_cast<double>(delay))), bits(expected));
                }
                const float result = line.read(1.5);
                KEEL_CHECK(std::isfinite(result));
                const float a = frame >= 2 ? input[frame - 2] : 0.0f;
                const float b = frame >= 1 ? input[frame - 1] : 0.0f;
                const float mean = static_cast<float>(0.5 * (static_cast<double>(a) + static_cast<double>(b)));
                KEEL_CHECK(ulps(result, mean) <= 1);
                if (plan[0] == 1) {
                    reference[frame] = result;
                } else {
                    KEEL_CHECK_EQ(bits(result), bits(reference[frame]));
                }
            }
            at += count;
        }
    }
    float result = 0;
    KEEL_CHECK_REALTIME_SAFE("actual Linear DelayLine extremes", [&]() noexcept {
        line.write(maxFloat);
        line.write(-maxFloat);
        line.write(maxFloat);
        result = line.read(1.0);
    });
    KEEL_CHECK_EQ(bits(result), bits(-maxFloat));
}
