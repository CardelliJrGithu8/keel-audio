#include <keel/bench/bench.hpp>
#include <keel/dsp/interpolation.hpp>
#include <keel/rt/denormals.hpp>

#include <array>
#include <cstdint>
#include <limits>

using namespace keel;
namespace {
void measureLinear(bench::State& state, std::uint32_t count, bool extreme, float fraction) {
    rt::DenormalGuard denormals;
    std::array<float, 512> input{}, fractions{}, output{};
    const float level = extreme ? 0.75f * std::numeric_limits<float>::max() : 0.75f;
    for (std::uint32_t i = 0; i < input.size(); ++i) {
        input[i] = (i & 1U) ? -level : level;
        fractions[i] = fraction;
    }
    const volatile float* runtimeInput = input.data();
    const volatile float* runtimeFractions = fractions.data();
    state.setFrames(count).setSampleRate(48000);
    state.measure([&]() noexcept {
        for (std::uint32_t i = 0; i < count; ++i) {
            const std::array taps = {runtimeInput[i], runtimeInput[(i + 1) & 511U]};
            output[i] = dsp::interp::Linear{}.readWrapped(taps.data(), 1, std::int64_t{0}, runtimeFractions[i]);
        }
        for (std::uint32_t i = 0; i < count; ++i) {
            bench::doNotOptimize(output[i]);
        }
    });
}
} // namespace

KEEL_BENCH(dsp_linear_limits_zero) { measureLinear(state, 0, false, 0.0f); }
KEEL_BENCH(dsp_linear_limits_integer_audio_512) { measureLinear(state, 512, false, 0.0f); }
KEEL_BENCH(dsp_linear_limits_fraction_audio_512) { measureLinear(state, 512, false, 0.375f); }
KEEL_BENCH(dsp_linear_limits_integer_extreme_512) { measureLinear(state, 512, true, 0.0f); }
KEEL_BENCH(dsp_linear_limits_fraction_extreme_512) { measureLinear(state, 512, true, 0.375f); }
