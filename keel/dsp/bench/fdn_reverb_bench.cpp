#include <keel/bench/bench.hpp>
#include <keel/dsp/fdn_reverb.hpp>
#include <keel/dsp/noise.hpp>
#include <keel/rt/denormals.hpp>

#include <array>

using namespace keel;

namespace {

// One stereo 512-frame block at 48 kHz through a network that already holds a dense tail, with
// a noise input so the diffusers and the injection do real work. `depth` 0 disables the
// modulation, which leaves the allpasses static (their cost stays; only the sine is skipped).
void measureReverb(bench::State& state, std::uint32_t lines, float depth) {
    rt::DenormalGuard denormals;
    constexpr std::uint32_t frames = 512;
    const base::NonRealtime nrt;
    dsp::FdnReverbConfig config;
    config.sampleRate = 48000.0;
    config.lineCount = lines;
    config.maxFrames = frames;
    dsp::FdnReverb reverb;
    if (!reverb.prepare(nrt, config)) {
        return;
    }
    dsp::FdnReverbSettings settings;
    settings.modulationDepth = depth;
    settings.modulationHz = 1.0f;
    reverb.setSettings(settings);
    reverb.reset();
    std::array<float, frames> inLeft{}, inRight{}, outLeft{}, outRight{};
    const dsp::WhiteNoise left(1, 0);
    const dsp::WhiteNoise right(1, 1);
    for (std::uint32_t frame = 0; frame < frames; ++frame) {
        inLeft[frame] = 0.25f * left.at(frame);
        inRight[frame] = 0.25f * right.at(frame);
    }
    for (int block = 0; block < 400; ++block) {
        reverb.process(inLeft.data(), inRight.data(), outLeft.data(), outRight.data(), frames);
    }
    state.setFrames(frames).setSampleRate(48000.0);
    state.measure([&]() noexcept {
        reverb.process(inLeft.data(), inRight.data(), outLeft.data(), outRight.data(), frames);
        bench::doNotOptimize(outLeft[frames - 1]);
        bench::doNotOptimize(outRight[frames - 1]);
    });
}

} // namespace

KEEL_BENCH(dsp_fdn_reverb_8_lines_stereo_512) { measureReverb(state, 8, 1.0f); }
KEEL_BENCH(dsp_fdn_reverb_16_lines_stereo_512) { measureReverb(state, 16, 1.0f); }
KEEL_BENCH(dsp_fdn_reverb_8_lines_unmodulated_stereo_512) { measureReverb(state, 8, 0.0f); }
