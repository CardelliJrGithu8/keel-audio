#include <keel/bench/bench.hpp>
#include <keel/dsp/rate_converter.hpp>
#include <keel/rt/denormals.hpp>

#include <array>
#include <cmath>

using namespace keel;
namespace {
template <class Sample>
void measureRate(bench::State& state, uint32_t in, uint32_t out) {
    base::NonRealtime nrt;
    rt::DenormalGuard denormals;
    dsp::RateConversionPlan plan;
    if (!plan.prepare(nrt, in, out)) {
        return;
    }
    dsp::RateConverter<Sample> converter;
    if (!converter.prepare(nrt, plan)) {
        return;
    }
    std::array<Sample, 512> input{};
    std::array<Sample, 4096> output{};
    for (size_t i = 0; i < input.size(); ++i) {
        input[i] = static_cast<Sample>(std::sin(.17 * static_cast<double>(i)));
    }
    state.setFrames(512).setSampleRate(in);
    state.measure([&]() noexcept {
        size_t at = 0;
        while (at < input.size()) {
            const auto r = converter.process(std::span<const Sample>(input).subspan(at), output);
            at += r.consumed;
            for (uint32_t i = 0; i < r.produced; ++i) {
                bench::doNotOptimize(output[i]);
            }
        }
    });
}
} // namespace
KEEL_BENCH(dsp_rate_float_44100_48000) {
    measureRate<float>(state, 44100, 48000);
}
KEEL_BENCH(dsp_rate_double_44100_48000) {
    measureRate<double>(state, 44100, 48000);
}
KEEL_BENCH(dsp_rate_float_96000_44100) {
    measureRate<float>(state, 96000, 44100);
}
KEEL_BENCH(dsp_rate_double_96000_44100) {
    measureRate<double>(state, 96000, 44100);
}
