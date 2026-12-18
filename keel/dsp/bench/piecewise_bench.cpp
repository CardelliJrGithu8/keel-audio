#include <keel/bench/bench.hpp>
#include <keel/dsp/adaa_waveshaper.hpp>
#include <keel/rt/denormals.hpp>

#include <array>
#include <cmath>
#include <numbers>

using namespace keel;
namespace {
template <class Sample, bool Antialias = true>
void measure(bench::State& state, uint32_t points) {
    base::NonRealtime nrt;
    rt::DenormalGuard denormals;
    std::array<dsp::CurvePoint, 64> data{};
    if (points == 2) {
        data[0] = {-1, -1};
        data[1] = {1, 1};
    } else if (points == 5) {
        data[0] = {-3, -1};
        data[1] = {-1, 1};
        data[2] = {0, 0};
        data[3] = {1, -1};
        data[4] = {3, 1};
    } else {
        for (uint32_t i = 0; i < points; ++i) {
            const double x = -4 + 8 * static_cast<double>(i) / (points - 1);
            data[i] = {x, std::sin(2 * x)};
        }
    }
    dsp::PiecewiseCurve curve;
    if (!curve.prepare(nrt, {data.data(), points})) {
        return;
    }
    dsp::AdaaWaveshaper<Sample> unit;
    if (!unit.prepare(nrt, curve)) {
        return;
    }
    std::array<Sample, 512> input{}, output{};
    for (uint32_t i = 0; i < input.size(); ++i) {
        input[i] = static_cast<Sample>(4 * std::sin(2 * std::numbers::pi * 11 * i / 512));
    }
    state.setFrames(512).setSampleRate(48000);
    state.measure([&]() noexcept {
        if constexpr (Antialias) {
            unit.process(input.data(), output.data(), 512);
        } else {
            for (uint32_t i = 0; i < 512; ++i) {
                output[i] = unit.transfer(input[i]);
            }
        }
        for (auto value : output) {
            bench::doNotOptimize(value);
        }
    });
}
} // namespace
KEEL_BENCH(dsp_piecewise_2_float) {
    measure<float>(state, 2);
}
KEEL_BENCH(dsp_piecewise_5_float) {
    measure<float>(state, 5);
}
KEEL_BENCH(dsp_piecewise_64_float) {
    measure<float>(state, 64);
}
KEEL_BENCH(dsp_piecewise_2_double) {
    measure<double>(state, 2);
}
KEEL_BENCH(dsp_piecewise_5_double) {
    measure<double>(state, 5);
}
KEEL_BENCH(dsp_piecewise_64_double) {
    measure<double>(state, 64);
}
KEEL_BENCH(dsp_piecewise_memoryless_5_float) {
    measure<float, false>(state, 5);
}
KEEL_BENCH(dsp_piecewise_memoryless_64_float) {
    measure<float, false>(state, 64);
}
