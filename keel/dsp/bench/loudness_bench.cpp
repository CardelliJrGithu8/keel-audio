#include <keel/bench/bench.hpp>
#include <keel/dsp/loudness.hpp>
#include <keel/dsp/true_peak.hpp>
#include <keel/rt/denormals.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <vector>

using namespace keel;

namespace {

constexpr double kRate = 48000.0;
constexpr std::uint32_t kFrames = 512;
constexpr std::size_t kSignalFrames = 93 * kFrames; // just under one second, cycled block by block

// A different tone per channel under a slow level change, so every stage (filters, windows, gating
// blocks, histograms) does its ordinary work.
std::vector<std::vector<float>> makeSignal(std::uint32_t channels) {
    std::vector<std::vector<float>> signal(channels, std::vector<float>(kSignalFrames));
    for (std::uint32_t c = 0; c < channels; ++c) {
        for (std::size_t n = 0; n < kSignalFrames; ++n) {
            const double t = static_cast<double>(n) / kRate;
            const double level = 0.05 + 0.2 * (1.0 + std::sin(2.0 * std::numbers::pi * 0.7 * t));
            signal[c][n] = static_cast<float>(
                level * std::sin(2.0 * std::numbers::pi * (220.0 * (c + 1) + 37.0) * t + 0.3 * c));
        }
    }
    return signal;
}

void measureLoudness(bench::State& state, std::uint32_t channelCount, bool readings) {
    rt::DenormalGuard denormals;
    base::NonRealtime nrt;
    dsp::LoudnessMeter meter;
    if (!meter.prepare(nrt, {kRate, channelCount})) {
        return;
    }
    const auto signal = makeSignal(channelCount);
    std::vector<const float*> channels(channelCount);
    std::size_t offset = 0;
    state.setFrames(kFrames).setSampleRate(kRate);
    state.measure([&]() noexcept {
        for (std::uint32_t c = 0; c < channelCount; ++c) {
            channels[c] = signal[c].data() + offset;
        }
        meter.process(channels.data(), kFrames);
        if (readings) {
            bench::doNotOptimize(meter.readings());
        } else {
            bench::doNotOptimize(meter.momentary());
        }
        offset = (offset + kFrames) % kSignalFrames;
    });
}

void measureTruePeak(bench::State& state) {
    rt::DenormalGuard denormals;
    base::NonRealtime nrt;
    dsp::TruePeakDetector<float> detector;
    if (!detector.prepare(nrt, kRate, 2)) {
        return;
    }
    const auto signal = makeSignal(2);
    std::size_t offset = 0;
    state.setFrames(kFrames).setSampleRate(kRate);
    state.measure([&]() noexcept {
        float peak = detector.process(0, signal[0].data() + offset, kFrames);
        const float right = detector.process(1, signal[1].data() + offset, kFrames);
        peak = right > peak ? right : peak;
        bench::doNotOptimize(peak);
        offset = (offset + kFrames) % kSignalFrames;
    });
}

} // namespace

KEEL_BENCH(dsp_loudness_48k_stereo_512) {
    measureLoudness(state, 2, false);
}
KEEL_BENCH(dsp_loudness_48k_6ch_512) {
    measureLoudness(state, 6, false);
}
KEEL_BENCH(dsp_loudness_48k_stereo_512_with_readings) {
    measureLoudness(state, 2, true);
}
KEEL_BENCH(dsp_true_peak_48k_stereo_512) {
    measureTruePeak(state);
}
