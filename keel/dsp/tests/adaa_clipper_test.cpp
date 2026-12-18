#include <keel/dsp/adaa_clipper.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

using namespace keel;

namespace {

float checkedTick(dsp::AdaaClipper<float>& clip, float sample) noexcept KEEL_RT {
    return clip.tick(sample); // Clang verifies the instantiated arithmetic path by inference.
}

// Independent numerical integration in time: no antiderivative/divided-difference formulas.
double quadrature(double previous, double input, dsp::ClipCurve curve) {
    constexpr int steps = 8192;
    double sum = 0.0;
    for (int i = 0; i < steps; ++i) {
        const double t = (static_cast<double>(i) + 0.5) / steps;
        const double x = previous * (1.0 - t) + input * t;
        const double clipped = std::fmin(1.0, std::fmax(-1.0, x));
        sum += curve == dsp::ClipCurve::Hard ? clipped : clipped * (1.5 - 0.5 * clipped * clipped);
    }
    return sum / steps;
}

template <class Sample>
void contracts(testing::Context& ctx) {
    for (const auto curve : {dsp::ClipCurve::Hard, dsp::ClipCurve::SoftCubic}) {
        dsp::AdaaClipper<Sample> clip(curve);
        for (const double level : {-100.0, -1.0, -0.25, 0.0, 0.75, 1.0, 100.0}) {
            const auto input = static_cast<Sample>(level);
            clip.reset(input);
            KEEL_CHECK_EQ(clip.tick(input), clip.transfer(input));
        }
        const Sample huge = std::numeric_limits<Sample>::max();
        clip.reset(huge);
        KEEL_CHECK_EQ(clip.tick(-huge), Sample{0});
        KEEL_CHECK_EQ(clip.tick(-huge), Sample{-1});
        clip.reset(huge);
        KEEL_CHECK_NEAR(clip.tick(-huge / Sample{2}), Sample{1} / Sample{3}, 1e-7);
        clip.reset();
        for (const Sample invalid : {std::numeric_limits<Sample>::infinity(), -std::numeric_limits<Sample>::infinity(),
                                     std::numeric_limits<Sample>::quiet_NaN()}) {
            static_cast<void>(clip.tick(Sample{2}));
            KEEL_CHECK_EQ(clip.tick(invalid), Sample{0});
            dsp::AdaaClipper<Sample> fresh(curve);
            KEEL_CHECK_EQ(clip.tick(Sample{1}), fresh.tick(Sample{1}));
            clip.reset(invalid);
            KEEL_CHECK_EQ(clip.tick(Sample{0}), Sample{0});
        }
        // Adjacent representable values at clipping joins must not lose precision or divide by zero.
        for (const Sample join : {Sample{-1}, Sample{0}, Sample{1}}) {
            const Sample neighbor = std::nextafter(join, Sample{2});
            clip.reset(join);
            KEEL_CHECK_NEAR(clip.tick(neighbor), clip.transfer(join), 2e-7);
        }
        clip.reset(Sample{2});
        static_cast<void>(clip.tick(Sample{0}));
        KEEL_CHECK_EQ(clip.tick(Sample{0}), Sample{0});
    }
}

} // namespace

KEEL_TEST(dsp_adaa_clipper_integrates_a_linearly_reconstructed_signal) {
    for (const auto curve : {dsp::ClipCurve::Hard, dsp::ClipCurve::SoftCubic}) {
        dsp::AdaaClipper<double> clip(curve);
        for (const double previous : {-4.0, -1.01, -1.0, -0.5, 0.0, 0.9, 1.0, 1.01, 4.0}) {
            for (const double input : {-4.0, -1.001, -1.0, -0.3, 0.0, 0.99, 1.0, 1.001, 4.0}) {
                clip.reset(previous);
                const double output = clip.tick(input);
                KEEL_CHECK_NEAR(output, quadrature(previous, input, curve), 8e-8);
                KEEL_CHECK(output >= -1.0 && output <= 1.0);
            }
        }
    }
}

KEEL_TEST(dsp_adaa_clipper_float_double_and_extreme_inputs) {
    contracts<float>(ctx);
    contracts<double>(ctx);
}

KEEL_TEST(dsp_adaa_clipper_linear_response_and_partition_independence) {
    dsp::AdaaClipper<double> linear;
    KEEL_CHECK_EQ(linear.tick(0.5), 0.25);
    KEEL_CHECK_EQ(linear.tick(0.0), 0.25);
    KEEL_CHECK_EQ(linear.tick(0.0), 0.0);
    constexpr std::uint32_t count = 4096;
    std::vector<float> signal(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        signal[i] = static_cast<float>(4.0 * std::sin(0.31 * i) + 0.125);
    }
    for (const auto curve : {dsp::ClipCurve::Hard, dsp::ClipCurve::SoftCubic}) {
        dsp::AdaaClipper<float> whole(curve), pieces(curve), inplace(curve);
        std::vector<float> reference(count), split(count), alias = signal;
        whole.process(signal.data(), reference.data(), count);
        inplace.process(alias.data(), alias.data(), count);
        constexpr std::uint32_t plan[] = {0, 1, 7, 64, 257, 512};
        std::uint32_t offset = 0;
        std::size_t block = 0;
        while (offset < count) {
            const std::uint32_t frames = std::min(plan[block++ % 6], count - offset);
            pieces.process(signal.data() + offset, split.data() + offset, frames);
            offset += frames;
        }
        KEEL_CHECK(alias == reference);
        KEEL_CHECK(split == reference);
        whole.reset();
        whole.process(nullptr, nullptr, 0);
        whole.process(signal.data(), split.data(), count);
        KEEL_CHECK(split == reference);
    }
}

KEEL_TEST(dsp_adaa_clipper_processing_is_realtime_safe) {
    if (!testing::RealtimeProbe::allocationDetectionAvailable()) {
        KEEL_SKIP("allocation interposition requires Guarded");
    }
    std::array<float, 128> samples{};
    dsp::AdaaClipper<float> clip(dsp::ClipCurve::SoftCubic);
    std::uint32_t violations = 0;
    {
        testing::RealtimeProbe probe;
        clip.reset();
        for (std::size_t i = 0; i < samples.size(); ++i) {
            samples[i] = checkedTick(clip, static_cast<float>(i) * 0.07f - 4.0f);
        }
        clip.process(samples.data(), samples.data(), static_cast<std::uint32_t>(samples.size()));
        violations = testing::RealtimeProbe::violations();
    }
    KEEL_CHECK_EQ(violations, 0u);
    KEEL_CHECK(samples[30] != 0.0f);
}
