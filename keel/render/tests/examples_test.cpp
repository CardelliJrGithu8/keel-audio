// The example models rendered through the offline host: noise is a pure function of position,
// the echo train is where and as loud as documented, and both are block-plan invariant.

#include <keel/base/rt_guard.hpp>
#include <keel/render/examples/echo_model.hpp>
#include <keel/render/examples/noise_model.hpp>
#include <keel/render/registry.hpp>
#include <keel/render/renderer.hpp>
#include <keel/testing/test.hpp>

#include <cmath>
#include <memory>

using namespace keel;
using keel::base::NonRealtime;
using keel::render::AudioFile;
using keel::render::BlockPlan;
using keel::render::ControlMap;
using keel::render::RenderOptions;
using keel::render::RenderStats;
using keel::render::Timeline;

namespace {

constexpr double kRate = 48000.0;

std::unique_ptr<processor::Instance> activeInstance(const NonRealtime& nrt, processor::HostLink& link, const char* name,
                                                    const ControlMap& controls, audio::ChannelLayout layout) {
    render::registerBuiltinModels();
    std::unique_ptr<processor::Instance> instance = render::createInstance(name, nrt, link, controls);
    if (!instance) {
        return nullptr;
    }
    std::vector<processor::BusConfig> buses;
    for (const processor::BusSpec& bus : instance->spec().buses) {
        buses.push_back(processor::BusConfig{bus.supports(layout) ? layout : bus.defaultLayout(), true});
    }
    processor::Configure configure;
    configure.sampleRate = kRate;
    configure.maxFrames = 256;
    configure.buses = std::span<const processor::BusConfig>(buses);
    configure.mode = processor::RenderMode::Offline;
    configure.nrt = &nrt;
    if (!instance->configure(configure).ok() || !instance->activate().ok()) {
        return nullptr;
    }
    return instance;
}

std::size_t firstDifference(const AudioFile& a, const AudioFile& b) {
    if (a.numChannels() != b.numChannels() || a.numFrames() != b.numFrames()) {
        return 0;
    }
    for (std::uint32_t c = 0; c < a.numChannels(); ++c) {
        for (std::int64_t f = 0; f < a.numFrames(); ++f) {
            if (a.at(c, f) != b.at(c, f)) {
                return static_cast<std::size_t>(f) + 1;
            }
        }
    }
    return static_cast<std::size_t>(a.numFrames()) + 1;
}

} // namespace

KEEL_TEST(render_registry_lists_the_builtin_models) {
    render::registerBuiltinModels();
    const std::vector<render::ModelInfo> models = render::registeredModels();
    bool gain = false;
    bool noise = false;
    bool echo = false;
    for (const render::ModelInfo& info : models) {
        gain = gain || info.name == "keel.Gain";
        noise = noise || info.name == "keel.Noise";
        echo = echo || info.name == "keel.Echo";
        KEEL_CHECK(!info.description.empty());
    }
    KEEL_CHECK(gain && noise && echo);
    const NonRealtime nrt;
    KEEL_CHECK(render::createInstance("keel.Nothing", nrt, processor::nullHostLink(), {}) == nullptr);
    KEEL_CHECK_EQ(render::controlValue({{"a", 5.0}}, "a", 1.0, 0.0, 2.0), 2.0);
    KEEL_CHECK_EQ(render::controlValue({}, "a", 1.0), 1.0);
}

KEEL_TEST(render_noise_depends_only_on_seed_level_and_position) {
    const NonRealtime nrt;
    processor::HostLink link;
    AudioFile reference;
    {
        std::unique_ptr<processor::Instance> instance = activeInstance(nrt, link, "keel.Noise", {{"seed", 3.0}, {"level", 0.5}}, audio::ChannelLayout::stereo());
        KEEL_REQUIRE(instance != nullptr);
        Timeline timeline;
        RenderStats stats;
        std::string error;
        KEEL_REQUIRE(render::render(*instance, BlockPlan::fixed(256), timeline, RenderOptions{}, AudioFile{}, 2000, reference, stats, error));
        KEEL_CHECK(stats.peak <= 0.5f);
        KEEL_CHECK(stats.peak > 0.4f);
        KEEL_CHECK(std::fabs(stats.dc) < 0.05);
        KEEL_CHECK_EQ(stats.rtViolations, 0u);
        if (base::guard::isCompiledIn()) {
            KEEL_CHECK_EQ(stats.allocations, 0u);
        }
    }
    for (const BlockPlan& plan : {BlockPlan::fixed(1), BlockPlan::pathological(256), BlockPlan::sequence({0, 17, 3, 200})}) {
        std::unique_ptr<processor::Instance> instance = activeInstance(nrt, link, "keel.Noise", {{"seed", 3.0}, {"level", 0.5}}, audio::ChannelLayout::stereo());
        KEEL_REQUIRE(instance != nullptr);
        Timeline timeline;
        AudioFile output;
        RenderStats stats;
        std::string error;
        KEEL_REQUIRE(render::render(*instance, plan, timeline, RenderOptions{}, AudioFile{}, 2000, output, stats, error));
        KEEL_CHECK_EQ(firstDifference(output, reference), 2001u);
    }
    {
        std::unique_ptr<processor::Instance> instance = activeInstance(nrt, link, "keel.Noise", {{"seed", 4.0}, {"level", 0.5}}, audio::ChannelLayout::stereo());
        KEEL_REQUIRE(instance != nullptr);
        Timeline timeline;
        AudioFile output;
        RenderStats stats;
        std::string error;
        KEEL_REQUIRE(render::render(*instance, BlockPlan::fixed(256), timeline, RenderOptions{}, AudioFile{}, 2000, output, stats, error));
        KEEL_CHECK(firstDifference(output, reference) < 2001u); // another seed: different noise
        KEEL_CHECK(output.at(0, 100) != output.at(1, 100));    // channels are independent streams
    }
}

KEEL_TEST(render_echo_repeats_an_impulse_at_the_delay_spacing_with_feedback_amplitudes) {
    const NonRealtime nrt;
    processor::HostLink link;
    const ControlMap controls{{"delaySeconds", 0.01}, {"feedback", 0.5}, {"mix", 0.8}};
    std::unique_ptr<processor::Instance> instance = activeInstance(nrt, link, "keel.Echo", controls, audio::ChannelLayout::mono());
    KEEL_REQUIRE(instance != nullptr);
    KEEL_CHECK(instance->tail() > 0u);

    AudioFile input;
    input.sampleRate = kRate;
    input.resize(1, 4000);
    input.channels[0][0] = 1.0f;
    Timeline timeline;
    AudioFile output;
    RenderStats stats;
    std::string error;
    KEEL_REQUIRE(render::render(*instance, BlockPlan::fixed(256), timeline, RenderOptions{}, input, 0, output, stats, error));
    const std::int64_t spacing = 480; // 0.01 s at 48 kHz
    KEEL_CHECK_EQ(output.at(0, 0), 1.0f);             // dry
    KEEL_CHECK_NEAR(output.at(0, spacing), 0.8f, 1e-5f);        // first echo: mix * feedback^0
    KEEL_CHECK_NEAR(output.at(0, 2 * spacing), 0.4f, 1e-5f);    // mix * feedback
    KEEL_CHECK_NEAR(output.at(0, 3 * spacing), 0.2f, 1e-5f);    // mix * feedback^2
    KEEL_CHECK_NEAR(output.at(0, spacing + 1), 0.0f, 1e-5f);    // nothing between echoes
    KEEL_CHECK_EQ(stats.rtViolations, 0u);
    if (base::guard::isCompiledIn()) {
        KEEL_CHECK_EQ(stats.allocations, 0u);
    }

    for (const BlockPlan& plan : {BlockPlan::fixed(1), BlockPlan::random(1, 256, 5), BlockPlan::sequence({0, 100, 0, 3})}) {
        std::unique_ptr<processor::Instance> other = activeInstance(nrt, link, "keel.Echo", controls, audio::ChannelLayout::mono());
        KEEL_REQUIRE(other != nullptr);
        AudioFile again;
        KEEL_REQUIRE(render::render(*other, plan, timeline, RenderOptions{}, input, 0, again, stats, error));
        KEEL_CHECK_EQ(firstDifference(again, output), 4001u);
    }
}
