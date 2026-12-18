#include <keel/bench/bench.hpp>
#include <keel/dsp/linked_compressor.hpp>
#include <keel/dsp/lookahead_limiter.hpp>
#include <keel/rt/denormals.hpp>

#include <array>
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

// A different tone per channel under a level that swings 30 dB twice a second, so the detector, the
// curve and both ballistics branches do their ordinary work above and below the threshold.
std::vector<std::vector<float>> makeSignal(std::uint32_t channels, double offsetHz) {
    std::vector<std::vector<float>> signal(channels, std::vector<float>(kSignalFrames));
    for (std::uint32_t c = 0; c < channels; ++c) {
        for (std::size_t n = 0; n < kSignalFrames; ++n) {
            const double t = static_cast<double>(n) / kRate;
            const double level =
                std::pow(10.0, (-30.0 + 15.0 * (1.0 + std::sin(2.0 * std::numbers::pi * 2.1 * t))) / 20.0);
            signal[c][n] = static_cast<float>(
                level * std::sin(2.0 * std::numbers::pi * (110.0 * (c + 1) + offsetHz) * t + 0.3 * c));
        }
    }
    return signal;
}

struct Options {
    dsp::LevelDetection detection = dsp::LevelDetection::Peak;
    dsp::ChannelLink link = dsp::ChannelLink::Max;
    float lookaheadSeconds = 0.0f;
    float highPassHz = 0.0f;
    bool externalKey = false;
};

void measureCompressor(bench::State& state, const Options& options) {
    rt::DenormalGuard denormals;
    base::NonRealtime nrt;
    dsp::LinkedCompressor compressor;
    dsp::LinkedCompressorConfig config;
    config.sampleRate = kRate;
    config.channels = 2;
    config.sidechainChannels = options.externalKey ? 2 : 0;
    config.maxLookaheadSeconds = 0.01;
    if (!compressor.prepare(nrt, config)) {
        return;
    }
    dsp::LinkedCompressorSettings settings;
    settings.thresholdDb = -24.0f;
    settings.ratio = 4.0f;
    settings.kneeDb = 6.0f;
    settings.attackSeconds = 0.003f;
    settings.releaseSeconds = 0.08f;
    settings.detection = options.detection;
    settings.link = options.link;
    settings.lookaheadSeconds = options.lookaheadSeconds;
    settings.sidechainHighPassHz = options.highPassHz;
    compressor.setSettings(settings);
    compressor.reset();
    const auto signal = makeSignal(2, 0.0);
    const auto key = makeSignal(2, 37.0);
    std::vector<float> left(kFrames);
    std::vector<float> right(kFrames);
    std::array<const float*, 2> inputs{};
    std::array<const float*, 2> keys{};
    const std::array<float*, 2> outputs{left.data(), right.data()};
    std::size_t offset = 0;
    state.setFrames(kFrames).setSampleRate(kRate);
    state.measure([&]() noexcept {
        inputs = {signal[0].data() + offset, signal[1].data() + offset};
        keys = {key[0].data() + offset, key[1].data() + offset};
        compressor.process(inputs.data(), outputs.data(), kFrames,
                           options.externalKey ? keys.data() : nullptr);
        bench::doNotOptimize(compressor.reduction());
        offset = (offset + kFrames) % kSignalFrames;
    });
}

void measureLimiter(bench::State& state, dsp::LimiterDetection detection) {
    rt::DenormalGuard denormals;
    base::NonRealtime nrt;
    dsp::LookaheadLimiter limiter;
    dsp::LookaheadLimiterConfig config;
    config.sampleRate = kRate;
    config.channels = 2;
    config.lookaheadSeconds = 0.005;
    config.detection = detection;
    if (!limiter.prepare(nrt, config)) {
        return;
    }
    dsp::LookaheadLimiterSettings settings;
    settings.ceilingDb = -12.0f; // the swinging level spends about half of each cycle above it
    settings.releaseSeconds = 0.05f;
    limiter.setSettings(settings);
    limiter.reset();
    const auto signal = makeSignal(2, 0.0);
    std::vector<float> left(kFrames);
    std::vector<float> right(kFrames);
    std::array<const float*, 2> inputs{};
    const std::array<float*, 2> outputs{left.data(), right.data()};
    std::size_t offset = 0;
    state.setFrames(kFrames).setSampleRate(kRate);
    state.measure([&]() noexcept {
        inputs = {signal[0].data() + offset, signal[1].data() + offset};
        limiter.process(inputs.data(), outputs.data(), kFrames);
        bench::doNotOptimize(limiter.reduction());
        offset = (offset + kFrames) % kSignalFrames;
    });
}

} // namespace

KEEL_BENCH(dsp_linked_compressor_48k_stereo_512_peak) {
    measureCompressor(state, {});
}
KEEL_BENCH(dsp_linked_compressor_48k_stereo_512_rms) {
    Options options;
    options.detection = dsp::LevelDetection::Rms;
    measureCompressor(state, options);
}
KEEL_BENCH(dsp_linked_compressor_48k_stereo_512_rms_unlinked_key_highpass_lookahead) {
    Options options;
    options.detection = dsp::LevelDetection::Rms;
    options.link = dsp::ChannelLink::Off;
    options.lookaheadSeconds = 0.005f;
    options.highPassHz = 120.0f;
    options.externalKey = true;
    measureCompressor(state, options);
}
KEEL_BENCH(dsp_lookahead_limiter_48k_stereo_512_sample_peak) {
    measureLimiter(state, dsp::LimiterDetection::SamplePeak);
}
KEEL_BENCH(dsp_lookahead_limiter_48k_stereo_512_true_peak) {
    measureLimiter(state, dsp::LimiterDetection::TruePeak);
}
