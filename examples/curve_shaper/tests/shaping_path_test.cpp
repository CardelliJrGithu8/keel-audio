#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include "../shaping_path.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

using namespace keel;
namespace {
// Independent dense causal FIR, zero stuffing and even-index decimation. Uses the
// existing public design coefficients but neither its polyphase processing nor histories.
std::vector<float> fir(const std::vector<float>& x, const std::vector<double>& h) {
    std::vector<float> y(x.size());
    for (size_t i = 0; i < x.size(); ++i) {
        double sum = 0;
        for (size_t j = 0; j < h.size() && j <= i; ++j) {
            sum += h[j] * static_cast<double>(x[i - j]);
        }
        y[i] = static_cast<float>(sum);
    }
    return y;
}
double softValue(double x) {
    return x <= -1 ? -1 : (x >= 1 ? 1 : 1.5 * x - .5 * x * x * x);
}
double primitive(double x) {
    return std::abs(x) >= 1 ? std::abs(x) - .375 : .75 * x * x - .125 * x * x * x * x;
}
std::vector<float> reference(const std::vector<float>& input, uint32_t factor, bool adaa) {
    const auto design = dsp::HalfBandDesign::make(63, 9);
    std::vector<double> h(63);
    h[31] = .5;
    for (uint32_t j = 0; j < design.sideTaps; ++j) {
        h[31 - (2 * j + 1)] = h[31 + (2 * j + 1)] = static_cast<double>(design.side[j]);
    }
    auto signal = input;
    for (uint32_t rate = 1; rate < factor; rate *= 2) {
        std::vector<float> stuffed(signal.size() * 2);
        for (size_t i = 0; i < signal.size(); ++i) {
            stuffed[i * 2] = 2 * signal[i];
        }
        signal = fir(stuffed, h);
    }
    double previous = 0;
    for (float& sample : signal) {
        const double x = 4 * static_cast<double>(sample);
        sample = static_cast<float>(
            adaa && x != previous ? (primitive(x) - primitive(previous)) / (x - previous) : softValue(x));
        previous = x;
    }
    // Existing 4x oversampler inserts two inner samples to pad its own FIR delay to 47.
    if (factor == 4) {
        for (size_t i = signal.size(); i-- > 2;) {
            signal[i] = signal[i - 2];
        }
        signal[0] = signal[1] = 0;
    }
    for (uint32_t rate = factor; rate > 1; rate /= 2) {
        auto filtered = fir(signal, h);
        signal.resize(signal.size() / 2);
        for (size_t i = 0; i < signal.size(); ++i) {
            signal[i] = filtered[2 * i];
        }
    }
    return signal;
}
} // namespace

KEEL_TEST(dsp_oversampled_shaping_matches_dense_fir_reference) {
    base::NonRealtime nrt;
    dsp::CubicCurve curve;
    const dsp::CurvePoint points[] = {{-1, -1}, {1, 1}};
    KEEL_REQUIRE(curve.prepare(nrt, points));
    std::vector<float> input(2051), actual(input.size());
    for (uint32_t i = 0; i < 1700; ++i) {
        input[i] = static_cast<float>(.7 * std::sin(.13 * i) + .2 * std::cos(.7 * i));
    }
    for (uint32_t factor : {1u, 2u, 4u}) {
        for (bool adaa : {false, true}) {
            examples::ShapingPath<dsp::CubicCurve> path;
            KEEL_REQUIRE(path.prepare(nrt, curve, 2, factor, 512, adaa));
            const auto expected = reference(input, factor, adaa);
            for (uint32_t at = 0; at < input.size();) {
                const uint32_t count = std::min<uint32_t>(512, static_cast<uint32_t>(input.size()) - at);
                KEEL_REQUIRE(path.process(0, input.data() + at, actual.data() + at, count, 4));
                at += count;
            }
            for (size_t i = 0; i < input.size(); ++i) {
                KEEL_CHECK_NEAR(actual[i], expected[i], 2e-5);
            }
            const double filterDelay = factor == 1 ? 0 : (factor == 2 ? 31 : 47);
            KEEL_CHECK_EQ(path.nominalDelaySamples(), filterDelay + (adaa ? .5 / factor : 0));
        }
    }
}

KEEL_TEST(dsp_oversampled_shaping_replay_reset_and_channels) {
    base::NonRealtime nrt;
    dsp::CubicCurve curve;
    const dsp::CurvePoint points[] = {{-3, -1}, {-1, 1}, {0, 0}, {1, -1}, {3, 1}};
    KEEL_REQUIRE(curve.prepare(nrt, points));
    std::array<float, 2051> input{}, expected{}, actual{}, silent{};
    for (uint32_t i = 0; i < input.size(); ++i) {
        input[i] = static_cast<float>(.8 * std::sin(.213 * i) + .1 * std::cos(.131 * i));
    }
    for (uint32_t factor : {1u, 2u, 4u}) {
        for (bool adaa : {false, true}) {
            examples::ShapingPath<dsp::CubicCurve> path;
            KEEL_REQUIRE(path.prepare(nrt, curve, 2, factor, 4096, adaa));
            KEEL_REQUIRE(path.process(0, input.data(), expected.data(), 2051, 4));
            KEEL_REQUIRE(path.process(1, silent.data(), actual.data(), 2051, 4));
            KEEL_CHECK(actual == silent);
            for (uint32_t block : {1u, 7u, 31u, 512u}) {
                path.reset();
                actual = input;
                for (uint32_t at = 0; at < input.size();) {
                    const auto count = std::min<uint32_t>(block, 2051 - at);
                    KEEL_REQUIRE(path.process(0, nullptr, nullptr, 0));
                    KEEL_REQUIRE(path.process(0, actual.data() + at, actual.data() + at, count, 4));
                    at += count;
                }
                KEEL_CHECK(actual == expected);
            }
            path.reset();
            bool okay = false;
            KEEL_CHECK_REALTIME_SAFE("oversampled shaping composition", [&]() noexcept {
                okay = path.process(0, input.data(), actual.data(), 512, 4);
            });
            KEEL_CHECK(okay);
            KEEL_CHECK(std::equal(actual.begin(), actual.begin() + 512, expected.begin()));
        }
    }
}

KEEL_TEST(dsp_oversampled_shaping_rejects_without_advancing) {
    base::NonRealtime nrt;
    dsp::PiecewiseCurve curve, empty;
    const dsp::CurvePoint points[] = {{-1, -1}, {1, 1}};
    KEEL_REQUIRE(curve.prepare(nrt, points));
    examples::ShapingPath<dsp::PiecewiseCurve> path, referencePath;
    float x = .2f, y = 7, expected = 0;
    KEEL_CHECK(path.process(0, nullptr, nullptr, 0));
    KEEL_CHECK(!path.process(0, &x, &y, 1));
    KEEL_REQUIRE(path.prepare(nrt, curve, 1, 4, 31));
    KEEL_REQUIRE(referencePath.prepare(nrt, curve, 1, 4, 31));
    KEEL_REQUIRE(path.process(0, &x, &y, 1));
    KEEL_REQUIRE(referencePath.process(0, &x, &expected, 1));
    y = 7;
    for (auto channels : {0u, 3u}) {
        KEEL_CHECK(!path.prepare(nrt, curve, channels, 2, 31));
    }
    for (auto factor : {0u, 3u, 8u}) {
        KEEL_CHECK(!path.prepare(nrt, curve, 1, factor, 31));
    }
    for (auto frames : {0u, 4097u}) {
        KEEL_CHECK(!path.prepare(nrt, curve, 1, 2, frames));
    }
    KEEL_CHECK(!path.prepare(nrt, empty, 1, 2, 31));
    KEEL_CHECK_EQ(path.nominalDelaySamples(), 47.125);
    KEEL_CHECK(!path.process(1, &x, &y, 1));
    KEEL_CHECK(!path.process(0, &x, &y, 32));
    KEEL_CHECK(!path.process(0, nullptr, &y, 1));
    KEEL_CHECK(!path.process(0, &x, nullptr, 1));
    for (double drive : {-1., 65., std::numeric_limits<double>::quiet_NaN()}) {
        KEEL_CHECK(!path.process(0, &x, &y, 1, drive));
    }
    for (float bad :
         {65.f, -65.f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()}) {
        // Invalid value comes AFTER a valid sample: whole call must be rejected before FIR state advances.
        std::array input{x, bad};
        std::array<float, 2> output{7, 7};
        KEEL_CHECK(!path.process(0, input.data(), output.data(), 2));
        KEEL_CHECK_EQ(output[0], 7.0f);
        KEEL_CHECK_EQ(output[1], 7.0f);
    }
    KEEL_CHECK_EQ(y, 7.0f);
    for (uint32_t i = 0; i < 128; ++i) {
        KEEL_REQUIRE(path.process(0, &x, &y, 1));
        KEEL_REQUIRE(referencePath.process(0, &x, &expected, 1));
        KEEL_CHECK_EQ(y, expected);
    }
    KEEL_REQUIRE(path.prepare(nrt, curve, 1, 1, 1));
    x = std::numeric_limits<float>::max();
    KEEL_CHECK(path.process(0, &x, &y, 1, 64));
    KEEL_CHECK_EQ(y, 1.0f);
}
