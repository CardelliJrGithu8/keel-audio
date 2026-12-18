// Frame costs of the spectral engine (ROADMAP M12): the STFT round trip per hop at several
// frame sizes, the phase vocoder per frame and the oscillator bank per hop. Frames and the
// sample rate are set so that the budget column shows the share of realtime one channel takes.

#include <keel/bench/bench.hpp>
#include <keel/spectral/phase_vocoder.hpp>
#include <keel/spectral/resynth.hpp>
#include <keel/spectral/stft.hpp>

#include <cmath>
#include <cstdint>
#include <vector>

using namespace keel;
using keel::base::NonRealtime;

namespace {

constexpr double kRate = 48000.0;

void benchStftIdentity(bench::State& state, uint32_t fftSize) {
    NonRealtime nrt;
    spectral::Stft stft;
    spectral::StftConfig config;
    config.fftSize = fftSize;
    config.hop = fftSize / 4;
    if (!stft.configure(nrt, config).ok()) {
        return;
    }
    std::vector<float> buffer(config.hop);
    for (uint32_t i = 0; i < config.hop; ++i) {
        buffer[i] = 0.5f * std::sin(0.031f * static_cast<float>(i));
    }
    const float* in = buffer.data();
    float* out = buffer.data();
    state.setFrames(config.hop).setSampleRate(kRate);
    state.measure([&]() noexcept {
        stft.process(&in, &out, config.hop, spectral::FrameHandler{});
        bench::doNotOptimize(buffer[3]);
    });
}

struct VocoderContext {
    spectral::PhaseVocoder vocoder;
    std::vector<float> magnitude;
    std::vector<float> frequency;

    static void process(void* context, uint32_t, std::span<dsp::Complex> bins) noexcept {
        auto* self = static_cast<VocoderContext*>(context);
        self->vocoder.analyse(bins, self->magnitude, self->frequency);
        self->vocoder.synthesise(self->magnitude, self->frequency, bins);
    }
};

void benchVocoder(bench::State& state, uint32_t fftSize, bool locking) {
    NonRealtime nrt;
    spectral::Stft stft;
    spectral::StftConfig config;
    config.fftSize = fftSize;
    config.hop = fftSize / 4;
    if (!stft.configure(nrt, config).ok()) {
        return;
    }
    VocoderContext context;
    if (!context.vocoder.configure(nrt, fftSize, config.hop).ok()) {
        return;
    }
    context.vocoder.setPhaseLocking(locking);
    context.magnitude.assign(stft.bins(), 0.0f);
    context.frequency.assign(stft.bins(), 0.0f);
    std::vector<float> buffer(config.hop);
    for (uint32_t i = 0; i < config.hop; ++i) {
        buffer[i] = 0.5f * std::sin(0.031f * static_cast<float>(i)) + 0.2f * std::sin(0.4f * static_cast<float>(i));
    }
    const float* in = buffer.data();
    float* out = buffer.data();
    const spectral::FrameHandler handler{&VocoderContext::process, &context};
    state.setFrames(config.hop).setSampleRate(kRate);
    state.measure([&]() noexcept {
        stft.process(&in, &out, config.hop, handler);
        bench::doNotOptimize(buffer[3]);
    });
}

} // namespace

KEEL_BENCH(spectral_stft_identity_256_hop_64) { benchStftIdentity(state, 256); }
KEEL_BENCH(spectral_stft_identity_1024_hop_256) { benchStftIdentity(state, 1024); }
KEEL_BENCH(spectral_stft_identity_4096_hop_1024) { benchStftIdentity(state, 4096); }
KEEL_BENCH(spectral_vocoder_1024_hop_256) { benchVocoder(state, 1024, false); }
KEEL_BENCH(spectral_vocoder_locked_1024_hop_256) { benchVocoder(state, 1024, true); }
KEEL_BENCH(spectral_vocoder_locked_4096_hop_1024) { benchVocoder(state, 4096, true); }

KEEL_BENCH(spectral_oscillator_bank_64_partials_hop_256) {
    NonRealtime nrt;
    spectral::OscillatorBank bank;
    if (!bank.configure(nrt, 64, 1024, 256).ok()) {
        return;
    }
    std::vector<spectral::Peak> peaks(64);
    for (uint32_t i = 0; i < 64; ++i) {
        peaks[i] = spectral::Peak{3.0f + 7.1f * static_cast<float>(i), 100.0f / static_cast<float>(i + 1), 0.1f * static_cast<float>(i)};
    }
    std::vector<float> out(256);
    state.setFrames(256).setSampleRate(kRate);
    state.measure([&]() noexcept {
        bank.setTargets(peaks, 0.001f);
        bank.render(out.data(), 256);
        bench::doNotOptimize(out[3]);
    });
}

namespace {

enum class LinkedBenchMode { Legacy, Identity, SharedMask };

void linkedBenchMask(void*, std::span<const std::span<dsp::Complex>> channels) noexcept KEEL_RT {
    // A same-frame shared mask, two channels, bounded per-bin work. No allocations or libm.
    for (std::size_t k = 0; k < channels[0].size(); ++k) {
        const auto left = channels[0][k];
        const auto right = channels[1][k];
        const float power = left.re * left.re + left.im * left.im + right.re * right.re + right.im * right.im;
        const float gain = 0.25f + 0.75f * power / (power + 8.0f);
        for (const auto bins : channels) {
            bins[k].re *= gain;
            bins[k].im *= gain;
        }
    }
}

void benchLinked(bench::State& state, LinkedBenchMode mode, bool zero = false) {
    const NonRealtime nrt;
    spectral::Stft stft;
    spectral::StftConfig config;
    config.channels = 2;
    if (!stft.configure(nrt, config).ok()) {
        return;
    }
    std::vector<float> left(config.hop), right(config.hop);
    std::vector<float> outLeft(config.hop), outRight(config.hop);
    for (uint32_t i = 0; i < config.hop; ++i) {
        left[i] = 0.5f * std::sin(0.031f * static_cast<float>(i));
        right[i] = 0.5f * std::sin(0.073f * static_cast<float>(i));
    }
    const float* in[2] = {left.data(), right.data()};
    float* out[2] = {outLeft.data(), outRight.data()};
    const uint32_t frames = zero ? 0 : config.hop;
    const spectral::LinkedFrameHandler handler{
        mode == LinkedBenchMode::SharedMask ? &linkedBenchMask : nullptr, nullptr};
    state.setFrames(frames).setSampleRate(kRate);
    state.measure([&]() noexcept {
        if (mode == LinkedBenchMode::Legacy) {
            stft.process(in, out, frames, {});
        } else {
            stft.processLinked(in, out, frames, handler);
        }
        bench::doNotOptimize(outLeft[3]);
    });
}

} // namespace

KEEL_BENCH(spectral_stft_stereo_legacy_zero) { benchLinked(state, LinkedBenchMode::Legacy, true); }
KEEL_BENCH(spectral_stft_stereo_linked_zero) { benchLinked(state, LinkedBenchMode::Identity, true); }
KEEL_BENCH(spectral_stft_stereo_legacy_identity_1024_hop_256) { benchLinked(state, LinkedBenchMode::Legacy); }
KEEL_BENCH(spectral_stft_stereo_linked_identity_1024_hop_256) { benchLinked(state, LinkedBenchMode::Identity); }
KEEL_BENCH(spectral_stft_stereo_linked_mask_1024_hop_256) { benchLinked(state, LinkedBenchMode::SharedMask); }
