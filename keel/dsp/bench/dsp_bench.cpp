// Per-sample cost of the reference-chain stages and the FFT (ROADMAP M3).

#include <keel/bench/bench.hpp>
#include <keel/dsp/fft.hpp>
#include <keel/dsp/halfband.hpp>
#include <keel/dsp/filters.hpp>
#include <keel/dsp/noise.hpp>
#include <keel/dsp/oscillator.hpp>
#include <keel/dsp/smoother.hpp>
#include <keel/rt/denormals.hpp>

#include <cmath>

#include <vector>

using namespace keel;
using keel::base::NonRealtime;

namespace {

constexpr uint32_t kFrames = 512;
constexpr double kRate = 48000.0;

} // namespace

KEEL_BENCH(dsp_oscillator_saw_512) {
    rt::DenormalGuard denormals;
    dsp::PolyBlepOscillator oscillator;
    oscillator.setWaveform(dsp::Waveform::Saw);
    oscillator.set(440.0, kRate);
    std::vector<float> out(kFrames);
    state.setFrames(kFrames).setSampleRate(kRate);
    state.measure([&]() noexcept {
        oscillator.process(out.data(), kFrames);
        bench::doNotOptimize(out[kFrames - 1]);
    });
}

KEEL_BENCH(dsp_oscillator_sine_512) {
    rt::DenormalGuard denormals;
    dsp::PolyBlepOscillator oscillator;
    oscillator.setWaveform(dsp::Waveform::Sine);
    oscillator.set(440.0, kRate);
    std::vector<float> out(kFrames);
    state.setFrames(kFrames).setSampleRate(kRate);
    state.measure([&]() noexcept {
        oscillator.process(out.data(), kFrames);
        bench::doNotOptimize(out[kFrames - 1]);
    });
}

KEEL_BENCH(dsp_svf_lowpass_512) {
    rt::DenormalGuard denormals;
    dsp::Svf filter;
    filter.set(1000.0, 0.707, kRate);
    dsp::WhiteNoise noise(1, 0);
    std::vector<float> in(kFrames);
    noise.process(in.data(), kFrames);
    float sink = 0.0f;
    state.setFrames(kFrames).setSampleRate(kRate);
    state.measure([&]() noexcept {
        for (uint32_t i = 0; i < kFrames; ++i) {
            sink += filter.tick(in[i]).lp;
        }
        bench::doNotOptimize(sink);
    });
}

KEEL_BENCH(dsp_biquad_lowpass_512) {
    rt::DenormalGuard denormals;
    dsp::Biquad filter;
    filter.setCoefficients(dsp::BiquadCoefficients::lowpass(1000.0, 0.707, kRate));
    dsp::WhiteNoise noise(1, 0);
    std::vector<float> in(kFrames);
    noise.process(in.data(), kFrames);
    float sink = 0.0f;
    state.setFrames(kFrames).setSampleRate(kRate);
    state.measure([&]() noexcept {
        for (uint32_t i = 0; i < kFrames; ++i) {
            sink += filter.tick(in[i]);
        }
        bench::doNotOptimize(sink);
    });
}

KEEL_BENCH(dsp_white_noise_512) {
    dsp::WhiteNoise noise(1, 0);
    std::vector<float> out(kFrames);
    state.setFrames(kFrames).setSampleRate(kRate);
    state.measure([&]() noexcept {
        noise.process(out.data(), kFrames);
        bench::doNotOptimize(out[kFrames - 1]);
    });
}

namespace {

void benchRealFft(bench::State& state, uint32_t size, bool inverse) {
    NonRealtime nrt;
    dsp::RealFft fft(nrt, size);
    std::vector<float> in(size);
    for (uint32_t i = 0; i < size; ++i) {
        in[i] = 0.5f * std::sin(0.037f * static_cast<float>(i));
    }
    std::vector<dsp::Complex> out(fft.bins());
    fft.forward(in, out);
    state.setItems(size);
    if (inverse) {
        state.measure([&]() noexcept {
            fft.inverse(out, in);
            bench::doNotOptimize(in[3]);
        });
    } else {
        state.measure([&]() noexcept {
            fft.forward(in, out);
            bench::doNotOptimize(out[3].re);
        });
    }
}

} // namespace

KEEL_BENCH(dsp_real_fft_256) { benchRealFft(state, 256, false); }
KEEL_BENCH(dsp_real_fft_1024) { benchRealFft(state, 1024, false); }
KEEL_BENCH(dsp_real_fft_1024_inverse) { benchRealFft(state, 1024, true); }
KEEL_BENCH(dsp_real_fft_4096) { benchRealFft(state, 4096, false); }
KEEL_BENCH(dsp_real_fft_16384) { benchRealFft(state, 16384, false); }

KEEL_BENCH(dsp_complex_fft_1024) {
    NonRealtime nrt;
    dsp::Fft fft(nrt, 1024);
    std::vector<dsp::Complex> data(1024);
    for (uint32_t i = 0; i < 1024; ++i) {
        data[i] = dsp::Complex{0.5f * std::sin(0.037f * static_cast<float>(i)), 0.25f};
    }
    state.setItems(1024);
    state.measure([&]() noexcept {
        fft.forward(data, data);
        bench::doNotOptimize(data[3].re);
    });
}

KEEL_BENCH(dsp_halfband_up_2x_512) {
    NonRealtime nrt;
    dsp::HalfBandUpsampler up;
    up.prepare(nrt, 1, dsp::HalfBandDesign::make(dsp::Oversampler::kDefaultTaps, dsp::Oversampler::kDefaultBeta));
    std::vector<float> in(kFrames, 0.25f);
    std::vector<float> out(2 * kFrames);
    state.setFrames(kFrames).setSampleRate(kRate);
    state.measure([&]() noexcept {
        up.process(0, in.data(), kFrames, out.data());
        bench::doNotOptimize(out[2 * kFrames - 1]);
    });
}

KEEL_BENCH(dsp_halfband_down_2x_512) {
    NonRealtime nrt;
    dsp::HalfBandDownsampler down;
    down.prepare(nrt, 1, dsp::HalfBandDesign::make(dsp::Oversampler::kDefaultTaps, dsp::Oversampler::kDefaultBeta));
    std::vector<float> in(2 * kFrames, 0.25f);
    std::vector<float> out(kFrames);
    state.setFrames(kFrames).setSampleRate(kRate);
    state.measure([&]() noexcept {
        down.process(0, in.data(), kFrames, out.data());
        bench::doNotOptimize(out[kFrames - 1]);
    });
}

KEEL_BENCH(dsp_oversampler_4x_round_trip_512) {
    NonRealtime nrt;
    dsp::Oversampler os;
    os.prepare(nrt, 1, 4, kFrames);
    std::vector<float> in(kFrames, 0.25f);
    std::vector<float> inner(4 * kFrames);
    std::vector<float> out(kFrames);
    state.setFrames(kFrames).setSampleRate(kRate);
    state.measure([&]() noexcept {
        os.up(0, in.data(), kFrames, inner.data());
        os.down(0, inner.data(), kFrames, out.data());
        bench::doNotOptimize(out[kFrames - 1]);
    });
}
