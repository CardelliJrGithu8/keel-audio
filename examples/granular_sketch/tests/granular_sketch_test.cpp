// The granular sketch through the offline host: a cloud from a live tone, a frozen cloud that
// keeps sounding after the input stops, the dry path at mix 0, bit-identical output under every
// block plan and in place, and realtime safety of every block.

#include <keel/examples/granular_sketch.hpp>
#include <keel/processor/instance.hpp>
#include <keel/render/block_plan.hpp>
#include <keel/render/golden.hpp>
#include <keel/render/renderer.hpp>
#include <keel/render/timeline.hpp>
#include <keel/testing/test.hpp>

#include <cmath>
#include <cstdio>
#include <memory>
#include <numbers>
#include <string_view>
#include <vector>

using namespace keel;
using keel::base::Frames;
using keel::base::NonRealtime;
using keel::examples::GranularSketch;
using keel::render::AudioFile;
using keel::render::BlockPlan;
using keel::render::RenderOptions;
using keel::render::RenderStats;
using keel::render::Timeline;

namespace {

constexpr double kRate = 48000.0;
constexpr Frames kMax = 512;

struct Rig {
    NonRealtime nrt;
    processor::HostLink link;
    std::unique_ptr<processor::Instance> instance;
    processor::BusConfig buses[2];
    bool ready = false;

    explicit Rig(audio::ChannelLayout layout = audio::ChannelLayout::stereo())
        : instance(processor::Instance::create<GranularSketch>(nrt, link)), buses{{layout, true}, {layout, true}} {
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

AudioFile toneFile(std::int64_t frames, std::int64_t stopAt = -1) {
    AudioFile file;
    file.sampleRate = kRate;
    file.resize(2, frames);
    for (std::int64_t i = 0; i < frames; ++i) {
        const float v = stopAt >= 0 && i >= stopAt
                            ? 0.0f
                            : 0.5f * static_cast<float>(std::sin(2.0 * std::numbers::pi * 330.0 * static_cast<double>(i) / kRate));
        file.channels[0][static_cast<std::size_t>(i)] = v;
        file.channels[1][static_cast<std::size_t>(i)] = 0.5f * v;
    }
    return file;
}

AudioFile renderSketch(Rig& rig, const BlockPlan& plan, Timeline timeline, const AudioFile& input, bool inPlace = false,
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

float rms(const std::vector<float>& signal, std::size_t start, std::size_t count) {
    double energy = 0.0;
    for (std::size_t i = start; i < start + count && i < signal.size(); ++i) {
        energy += static_cast<double>(signal[i]) * static_cast<double>(signal[i]);
    }
    return static_cast<float>(std::sqrt(energy / static_cast<double>(count)));
}

} // namespace

KEEL_TEST(granular_sketch_spec_and_defaults) {
    const processor::Spec& spec = GranularSketch::spec();
    KEEL_CHECK(std::string_view(spec.id) == "org.keel.examples.granular-sketch");
    KEEL_CHECK_EQ(spec.buses.size(), std::size_t{2});
    KEEL_CHECK_EQ(GranularSketch::table().size(), std::size_t{13});
    Rig rig;
    KEEL_REQUIRE(rig.ready);
    KEEL_CHECK_EQ(rig.instance->latency(), 0u);
}

KEEL_TEST(granular_sketch_makes_a_cloud_from_a_live_tone_and_holds_it_frozen) {
    Rig rig;
    KEEL_REQUIRE(rig.ready);
    const AudioFile input = toneFile(96000, 48000); // the tone stops after one second
    Timeline timeline;
    timeline.point(0, rig.index(GranularSketch::kDensityId), 200.0f);
    timeline.point(0, rig.index(GranularSketch::kSizeId), 60.0f);
    timeline.point(0, rig.index(GranularSketch::kDelayId), 100.0f);
    timeline.point(0, rig.index(GranularSketch::kPitchRandomId), 5.0f);
    timeline.point(0, rig.index(GranularSketch::kReverseId), 0.3f);
    timeline.point(36000, rig.index(GranularSketch::kFreezeId), 1.0f); // freeze while the tone still plays
    const AudioFile output = renderSketch(rig, BlockPlan::fixed(512), timeline, input);
    KEEL_REQUIRE_EQ(output.numFrames(), input.numFrames());
    KEEL_CHECK(rms(output.channels[0], 24000, 12000) > 0.05f); // the live cloud
    KEEL_CHECK(rms(output.channels[1], 24000, 12000) > 0.02f);
    KEEL_CHECK(rms(output.channels[0], 84000, 12000) > 0.02f); // still sounding 0.75 s after the input stopped
    for (const float v : output.channels[0]) {
        KEEL_CHECK(std::isfinite(v));
    }
    // Without the freeze the cloud drains once the ring holds silence behind the head.
    Rig unfrozen;
    KEEL_REQUIRE(unfrozen.ready);
    Timeline plain;
    plain.point(0, unfrozen.index(GranularSketch::kDensityId), 200.0f);
    plain.point(0, unfrozen.index(GranularSketch::kSizeId), 60.0f);
    plain.point(0, unfrozen.index(GranularSketch::kDelayId), 100.0f);
    const AudioFile drained = renderSketch(unfrozen, BlockPlan::fixed(512), plain, input);
    KEEL_CHECK(rms(drained.channels[0], 84000, 12000) < 1e-3f);
}

KEEL_TEST(granular_sketch_mix_zero_is_the_dry_input) {
    Rig rig;
    KEEL_REQUIRE(rig.ready);
    const AudioFile input = toneFile(12000);
    Timeline timeline;
    timeline.point(0, rig.index(GranularSketch::kMixId), 0.0f);
    const AudioFile output = renderSketch(rig, BlockPlan::fixed(480), timeline, input);
    float worst = 0.0f;
    for (std::size_t n = 0; n < 12000; ++n) {
        worst = std::fmax(worst, std::fabs(output.channels[0][n] - input.channels[0][n]));
        worst = std::fmax(worst, std::fabs(output.channels[1][n] - input.channels[1][n]));
    }
    KEEL_CHECK(worst < 1e-6f);
}

KEEL_TEST(granular_sketch_output_is_independent_of_the_block_plan_and_works_in_place) {
    const AudioFile input = toneFile(30000, 15000);
    Timeline timeline;
    const params::Table& table = GranularSketch::table();
    timeline.point(0, table.indexOf(GranularSketch::kDensityId).value_or(0), 150.0f);
    timeline.point(0, table.indexOf(GranularSketch::kSizeId).value_or(1), 50.0f);
    timeline.point(0, table.indexOf(GranularSketch::kPitchRandomId).value_or(3), 7.0f);
    timeline.point(0, table.indexOf(GranularSketch::kReverseId).value_or(6), 0.5f);
    timeline.point(9000, table.indexOf(GranularSketch::kPitchId).value_or(2), 7.0f);
    timeline.point(12000, table.indexOf(GranularSketch::kFreezeId).value_or(10), 1.0f);
    timeline.point(20000, table.indexOf(GranularSketch::kMixId).value_or(11), 0.5f);
    Rig reference;
    KEEL_REQUIRE(reference.ready);
    const AudioFile expected = renderSketch(reference, BlockPlan::fixed(512), timeline, input);
    const BlockPlan plans[] = {BlockPlan::fixed(1), BlockPlan::fixed(97), BlockPlan::random(1, 512, 5), BlockPlan::pathological(512)};
    for (const BlockPlan& plan : plans) {
        Rig rig;
        KEEL_REQUIRE(rig.ready);
        const AudioFile actual = renderSketch(rig, plan, timeline, input);
        KEEL_CHECK(render::compare(actual, expected, render::Tolerance::exact()).equal);
    }
    Rig inPlace;
    KEEL_REQUIRE(inPlace.ready);
    RenderStats stats;
    const AudioFile aliased = renderSketch(inPlace, BlockPlan::fixed(256), timeline, input, true, &stats);
    KEEL_CHECK(render::compare(aliased, expected, render::Tolerance::exact()).equal);
    KEEL_CHECK_EQ(stats.rtViolations, std::uint64_t{0});
    KEEL_CHECK_EQ(stats.allocations, std::uint64_t{0});
    KEEL_CHECK(stats.aliased);
}
