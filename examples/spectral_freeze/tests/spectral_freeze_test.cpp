// The spectral freeze through the offline host: the identity delayed by the latency while
// unfrozen, a held tone after the input stops, a pitch shift of the held tone, bit-identical
// output under every block plan and in place, and realtime safety of every block.

#include <keel/dsp/fft.hpp>
#include <keel/examples/spectral_freeze.hpp>
#include <keel/processor/instance.hpp>
#include <keel/render/block_plan.hpp>
#include <keel/render/golden.hpp>
#include <keel/render/renderer.hpp>
#include <keel/render/timeline.hpp>
#include <keel/spectral/resynth.hpp>
#include <keel/spectral/window.hpp>
#include <keel/testing/test.hpp>

#include <cmath>
#include <cstdio>
#include <memory>
#include <numbers>
#include <vector>

using namespace keel;
using keel::base::Frames;
using keel::base::NonRealtime;
using keel::examples::SpectralFreeze;
using keel::render::AudioFile;
using keel::render::BlockPlan;
using keel::render::RenderOptions;
using keel::render::RenderStats;
using keel::render::Timeline;

namespace {

constexpr double kRate = 48000.0;
constexpr Frames kMax = 512;
constexpr std::uint32_t kN = SpectralFreeze::kFftSize;

struct Rig {
    NonRealtime nrt;
    processor::HostLink link;
    std::unique_ptr<processor::Instance> instance;
    processor::BusConfig buses[2];
    bool ready = false;

    explicit Rig(audio::ChannelLayout layout = audio::ChannelLayout::stereo())
        : instance(processor::Instance::create<SpectralFreeze>(nrt, link)), buses{{layout, true}, {layout, true}} {
        processor::Configure configure;
        configure.sampleRate = kRate;
        configure.maxFrames = kMax;
        configure.buses = std::span<const processor::BusConfig>(buses, 2);
        configure.mode = processor::RenderMode::Offline;
        configure.nrt = &nrt;
        ready = instance->configure(configure).ok() && instance->activate().ok();
    }
    [[nodiscard]] std::uint32_t index(params::Id id) const { return instance->parameters().indexOf(id).value_or(0); }
};

AudioFile sineFile(std::int64_t frames, double frequencyBins, float amplitude, std::int64_t stopAt = -1) {
    AudioFile file;
    file.sampleRate = kRate;
    file.resize(2, frames);
    for (std::int64_t i = 0; i < frames; ++i) {
        const float v = stopAt >= 0 && i >= stopAt
                            ? 0.0f
                            : amplitude * static_cast<float>(std::sin(2.0 * std::numbers::pi * frequencyBins * static_cast<double>(i) / kN));
        file.channels[0][static_cast<std::size_t>(i)] = v;
        file.channels[1][static_cast<std::size_t>(i)] = 0.5f * v;
    }
    return file;
}

AudioFile renderFreeze(Rig& rig, const BlockPlan& plan, Timeline timeline, const AudioFile& input, bool inPlace = false,
                       RenderStats* statsOut = nullptr) {
    timeline.sort();
    RenderOptions options;
    options.realtimeCheck = true;
    options.inPlace = inPlace;
    AudioFile output;
    RenderStats stats;
    std::string error;
    if (!rig.ready) {
        std::printf("rig not ready: configure or activate failed\n");
        return output;
    }
    if (!render::render(*rig.instance, plan, timeline, options, input, input.numFrames(), output, stats, error)) {
        std::printf("render failed: %s\n", error.c_str());
        return AudioFile{};
    }
    if (statsOut != nullptr) {
        *statsOut = stats;
    }
    return output;
}

struct Tone {
    float frequencyBins = 0.0f;
    float amplitude = 0.0f;
};

Tone measureTone(const NonRealtime& nrt, const std::vector<float>& signal, std::size_t start) {
    std::vector<float> window(kN);
    spectral::fillWindow(spectral::WindowShape::Hann, window);
    std::vector<float> frame(kN);
    double sum = 0.0;
    for (std::uint32_t i = 0; i < kN; ++i) {
        frame[i] = signal[start + i] * window[i];
        sum += static_cast<double>(window[i]);
    }
    dsp::RealFft fft(nrt, kN);
    std::vector<dsp::Complex> bins(fft.bins());
    fft.forward(frame, bins);
    spectral::Peak peaks[1];
    if (spectral::pickPeaks(bins, 0.0f, peaks) == 0) {
        return {};
    }
    return Tone{peaks[0].frequency, 2.0f * peaks[0].magnitude / static_cast<float>(sum)};
}

} // namespace

KEEL_TEST(spectral_freeze_spec_and_latency) {
    const processor::Spec& spec = SpectralFreeze::spec();
    KEEL_CHECK(std::string_view(spec.id) == "org.keel.examples.spectral-freeze");
    KEEL_CHECK_EQ(spec.buses.size(), std::size_t{2});
    KEEL_CHECK_EQ(SpectralFreeze::table().size(), std::size_t{4});
    Rig rig;
    KEEL_REQUIRE(rig.ready);
    KEEL_CHECK_EQ(rig.instance->latency(), SpectralFreeze::kFftSize - 1);
}

KEEL_TEST(spectral_freeze_is_the_identity_delayed_by_its_latency_while_unfrozen) {
    Rig rig;
    KEEL_REQUIRE(rig.ready);
    const AudioFile input = sineFile(12000, 37.3, 0.5f);
    const AudioFile output = renderFreeze(rig, BlockPlan::fixed(480), Timeline{}, input);
    KEEL_REQUIRE_EQ(output.numFrames(), input.numFrames());
    const std::size_t latency = SpectralFreeze::kFftSize - 1;
    float worst = 0.0f;
    for (std::uint32_t c = 0; c < 2; ++c) {
        for (std::size_t n = SpectralFreeze::kFftSize; n < 12000; ++n) {
            worst = std::fmax(worst, std::fabs(output.channels[c][n] - input.channels[c][n - latency]));
        }
    }
    KEEL_CHECK(worst < 2e-5f);
}

KEEL_TEST(spectral_freeze_holds_a_tone_after_the_input_stops) {
    Rig rig;
    KEEL_REQUIRE(rig.ready);
    const AudioFile input = sineFile(48000, 61.6, 0.4f, 12000); // the tone stops at frame 12000
    Timeline timeline;
    timeline.point(6000, rig.index(SpectralFreeze::kFreezeId), 1.0f); // freeze while the tone plays
    const AudioFile output = renderFreeze(rig, BlockPlan::fixed(512), timeline, input);
    KEEL_REQUIRE_EQ(output.numFrames(), input.numFrames());
    const Tone late = measureTone(rig.nrt, output.channels[0], 40000);
    KEEL_CHECK_NEAR(late.frequencyBins, 61.6f, 0.15f);
    KEEL_CHECK_NEAR(late.amplitude, 0.4f, 0.06f);
    const Tone right = measureTone(rig.nrt, output.channels[1], 40000);
    KEEL_CHECK_NEAR(right.amplitude, 0.2f, 0.03f); // the second channel is frozen on its own
    // Unfreezing lets the (silent) input through again: the held tone dies within a frame.
    timeline.point(24000, rig.index(SpectralFreeze::kFreezeId), 0.0f);
    rig.instance->reset();
    const AudioFile released = renderFreeze(rig, BlockPlan::fixed(512), timeline, input);
    float peak = 0.0f;
    for (std::size_t n = 30000; n < 48000; ++n) {
        peak = std::fmax(peak, std::fabs(released.channels[0][n]));
    }
    KEEL_CHECK(peak < 1e-3f);
}

KEEL_TEST(spectral_freeze_shifts_the_held_tone_by_semitones) {
    Rig rig;
    KEEL_REQUIRE(rig.ready);
    const AudioFile input = sineFile(48000, 61.6, 0.4f, 12000);
    Timeline timeline;
    timeline.point(6000, rig.index(SpectralFreeze::kFreezeId), 1.0f);
    timeline.point(0, rig.index(SpectralFreeze::kShiftId), 12.0f); // an octave up
    const AudioFile output = renderFreeze(rig, BlockPlan::fixed(512), timeline, input);
    const Tone late = measureTone(rig.nrt, output.channels[0], 40000);
    KEEL_CHECK_NEAR(late.frequencyBins, 123.2f, 0.3f);
    KEEL_CHECK_NEAR(late.amplitude, 0.4f, 0.08f);
}

KEEL_TEST(spectral_freeze_output_is_independent_of_the_block_plan_and_works_in_place) {
    const AudioFile input = sineFile(30000, 44.4, 0.5f, 15000);
    Timeline timeline;
    timeline.point(5000, SpectralFreeze::table().indexOf(SpectralFreeze::kFreezeId).value_or(0), 1.0f);
    timeline.point(9000, SpectralFreeze::table().indexOf(SpectralFreeze::kShiftId).value_or(2), 7.0f);
    timeline.point(20000, SpectralFreeze::table().indexOf(SpectralFreeze::kMixId).value_or(1), 0.5f);
    Rig reference;
    KEEL_REQUIRE(reference.ready);
    const AudioFile expected = renderFreeze(reference, BlockPlan::fixed(512), timeline, input);
    const BlockPlan plans[] = {BlockPlan::fixed(1), BlockPlan::fixed(97), BlockPlan::random(1, 512, 7), BlockPlan::pathological(512)};
    for (const BlockPlan& plan : plans) {
        Rig rig;
        KEEL_REQUIRE(rig.ready);
        const AudioFile actual = renderFreeze(rig, plan, timeline, input);
        KEEL_CHECK(render::compare(actual, expected, render::Tolerance::exact()).equal);
    }
    Rig inPlace;
    KEEL_REQUIRE(inPlace.ready);
    RenderStats stats;
    const AudioFile aliased = renderFreeze(inPlace, BlockPlan::fixed(256), timeline, input, true, &stats);
    KEEL_CHECK(render::compare(aliased, expected, render::Tolerance::exact()).equal);
    KEEL_CHECK_EQ(stats.rtViolations, std::uint64_t{0});
    KEEL_CHECK_EQ(stats.allocations, std::uint64_t{0});
    KEEL_CHECK(stats.aliased);
}
