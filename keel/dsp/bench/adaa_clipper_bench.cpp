#include <keel/bench/bench.hpp>
#include <keel/dsp/adaa_clipper.hpp>
#include <keel/rt/denormals.hpp>

#include <array>
#include <cmath>
#include <numbers>

using namespace keel;

namespace {

template <class Sample, bool Antialias>
void measureClip(bench::State& state, dsp::ClipCurve curve) {
    rt::DenormalGuard denormals;
    constexpr std::uint32_t frames = 512;
    std::array<Sample, frames> input{}, output{};
    for (std::uint32_t i = 0; i < frames; ++i) {
        input[i] = static_cast<Sample>(4.0 * std::sin(2.0 * std::numbers::pi * 11.0 * i / frames));
    }
    dsp::AdaaClipper<Sample> clip(curve);
    state.setFrames(frames).setSampleRate(48000.0);
    state.measure([&]() noexcept {
        if constexpr (Antialias) {
            clip.process(input.data(), output.data(), frames);
        } else {
            for (std::uint32_t i = 0; i < frames; ++i) {
                output[i] = clip.transfer(input[i]);
            }
        }
        // Consume every frame: the memoryless baseline must not collapse to its last sample.
        // These benchmark times include this common output-consumption overhead.
        for (const Sample value : output) {
            bench::doNotOptimize(value);
        }
    });
}

} // namespace

KEEL_BENCH(dsp_adaa_hard_float_512) { measureClip<float, true>(state, dsp::ClipCurve::Hard); }
KEEL_BENCH(dsp_adaa_soft_cubic_float_512) { measureClip<float, true>(state, dsp::ClipCurve::SoftCubic); }
KEEL_BENCH(dsp_adaa_hard_double_512) { measureClip<double, true>(state, dsp::ClipCurve::Hard); }
KEEL_BENCH(dsp_adaa_soft_cubic_double_512) { measureClip<double, true>(state, dsp::ClipCurve::SoftCubic); }
KEEL_BENCH(dsp_memoryless_hard_float_512) { measureClip<float, false>(state, dsp::ClipCurve::Hard); }
KEEL_BENCH(dsp_memoryless_soft_cubic_float_512) { measureClip<float, false>(state, dsp::ClipCurve::SoftCubic); }
