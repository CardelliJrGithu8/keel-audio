// Built by scripts/sdk_smoke.py inside an external product, against the installed SDK and with the product's own
// defaults (keel_target_defaults: warnings as errors). A stable API deprecated for one release (docs/SDK.md §5) must
// still compile there, and must behave as the form that replaces it.

#include <keel/base/roles.hpp>
#include <keel/dsp/delay_line.hpp>
#include <keel/dsp/interpolation.hpp>
#include <keel/dsp/sinc_table.hpp>
#include <keel/params/pipeline.hpp>
#include <keel/params/table.hpp>
#include <keel/params/value_store.hpp>
#include <keel/processor/control_bridge.hpp>
#include <keel/processor/host_link.hpp>
#include <keel/processor/instance.hpp>
#include <keel/processor/testing/gain_model.hpp>
#include <keel/render/renderer.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <span>
#include <string>
#include <vector>

int main() {
    const keel::base::NonRealtime nrt;

    // DelayLine::allocate without the token (deprecated 2026-09-16).
    keel::dsp::DelayLine<keel::dsp::interp::Hermite4> deprecatedLine;
    keel::dsp::DelayLine<keel::dsp::interp::Hermite4> currentLine;
    if (!deprecatedLine.allocate(100).ok() || !currentLine.allocate(nrt, 100).ok() ||
        deprecatedLine.capacity() != currentLine.capacity() || deprecatedLine.allocate(0).ok()) {
        std::puts("deprecated DelayLine::allocate does not behave as allocate(nrt, frames)");
        return 1;
    }
    for (int i = 0; i < 300; ++i) {
        const float x = static_cast<float>(i % 13) * 0.25f;
        deprecatedLine.write(x);
        currentLine.write(x);
        if (deprecatedLine.read(37.5) != currentLine.read(37.5)) {
            std::puts("deprecated DelayLine::allocate reads differently from allocate(nrt, frames)");
            return 1;
        }
    }

    // SincTable's constructors without the token (deprecated 2026-09-16).
    const keel::dsp::SincTable deprecatedTable(8, 64);
    const keel::dsp::SincTable currentTable(nrt, 8, 64);
    const keel::dsp::SincTable deprecatedCustom(16, 32, 7.0, 0.8);
    const keel::dsp::SincTable currentCustom(nrt, 16, 32, 7.0, 0.8);
    if (deprecatedTable.rows() != currentTable.rows() || deprecatedCustom.rows() != currentCustom.rows()) {
        std::puts("deprecated SincTable constructors build a different table");
        return 1;
    }
    for (int p = 0; p < currentTable.rows(); ++p) {
        for (std::size_t k = 0; k < 8; ++k) {
            if (deprecatedTable.row(p)[k] != currentTable.row(p)[k]) {
                std::puts("deprecated SincTable(taps, oversample) builds different rows");
                return 1;
            }
        }
    }
    for (int p = 0; p < currentCustom.rows(); ++p) {
        for (std::size_t k = 0; k < 16; ++k) {
            if (deprecatedCustom.row(p)[k] != currentCustom.row(p)[k]) {
                std::puts("deprecated SincTable(taps, oversample, beta, cutoff) builds different rows");
                return 1;
            }
        }
    }

    // The edit queue's forms (deprecated 2026-09-30): popEdit takes what drainEdits hands over, in the
    // same order, the capacity is ignored, and nothing is dropped.
    keel::params::Table::Builder builder;
    builder.add(keel::params::Spec{.id = keel::params::Id::of("probe.level"),
                                   .name = "Level",
                                   .shortName = "Level",
                                   .unit = "",
                                   .mapping = keel::params::Mapping::linear(0.0f, 1.0f),
                                   .defaultPlain = 0.0f,
                                   .smoothing = {keel::params::Smoothing::None, 0.0f},
                                   .flags = keel::params::Automatable});
    builder.add(keel::params::Spec{.id = keel::params::Id::of("probe.tone"),
                                   .name = "Tone",
                                   .shortName = "Tone",
                                   .unit = "",
                                   .mapping = keel::params::Mapping::linear(0.0f, 1.0f),
                                   .defaultPlain = 0.0f,
                                   .smoothing = {keel::params::Smoothing::None, 0.0f},
                                   .flags = keel::params::Automatable});
    const keel::params::Table table = builder.build();
    keel::params::ValueStore currentStore(nrt, table);
    keel::params::ValueStore deprecatedStore(nrt, table, 256);
    for (keel::params::ValueStore* store : {&currentStore, &deprecatedStore}) {
        store->beginGesture(1);
        store->set(1, 0.25f);
        store->set(1, 0.5f);
        store->endGesture(1);
        store->set(0, 0.75f);
    }
    std::vector<keel::params::EditEvent> drained;
    static_cast<void>(currentStore.drainEdits([&](const keel::params::EditEvent& event) {
        drained.push_back(event);
        return true;
    }));
    std::vector<keel::params::EditEvent> popped;
    keel::params::EditEvent event{};
    while (deprecatedStore.popEdit(event)) {
        popped.push_back(event);
    }
    if (drained.size() != 4 || popped.size() != drained.size()) {
        std::puts("deprecated ValueStore::popEdit takes a different number of edits from drainEdits");
        return 1;
    }
    for (std::size_t i = 0; i < drained.size(); ++i) {
        if (popped[i].kind != drained[i].kind || popped[i].param != drained[i].param ||
            popped[i].plain != drained[i].plain || popped[i].generation != drained[i].generation) {
            std::puts("deprecated ValueStore::popEdit takes edits differently from drainEdits");
            return 1;
        }
    }
    keel::processor::HostLink link;
    keel::processor::ControlBridge bridge(deprecatedStore, link);
    if (deprecatedStore.droppedEdits() != 0 || bridge.droppedEdits() != 0 || deprecatedStore.pendingEdits() != 0) {
        std::puts("deprecated droppedEdits reports a dropped edit, or popEdit left one waiting");
        return 1;
    }

    // The pipeline's echo rule (deprecated 2026-09-30): it does nothing, and its timeout is ignored.
    keel::params::Pipeline pipeline(currentStore);
    keel::params::PipelineConfig config;
    config.echoTimeoutBlocks = 3;
    if (!pipeline.prepare(nrt, config).ok()) {
        std::puts("a PipelineConfig with the deprecated echoTimeoutBlocks set does not prepare");
        return 1;
    }
    pipeline.expectEcho(0, currentStore.generation(0));
    if (pipeline.echoPending(0)) {
        std::puts("deprecated Pipeline::echoPending reports an echo");
        return 1;
    }

    // RenderOptions::publishSnapshots (deprecated 2026-10-03) is ignored: the instance publishes after every
    // block, so a render with it either way leaves Control the timeline's last value and the same audio.
    std::vector<float> rendered[2];
    for (int asked = 0; asked < 2; ++asked) {
        keel::processor::HostLink renderLink;
        std::unique_ptr<keel::processor::Instance> instance =
            keel::processor::Instance::create<keel::processor::testing::GainModel>(nrt, renderLink);
        const keel::processor::BusConfig buses[2] = {{keel::audio::ChannelLayout::stereo(), true},
                                                     {keel::audio::ChannelLayout::stereo(), true}};
        keel::processor::Configure configure;
        configure.sampleRate = 48000.0;
        configure.maxFrames = 256;
        configure.buses = std::span<const keel::processor::BusConfig>(buses, 2);
        configure.mode = keel::processor::RenderMode::Offline;
        configure.nrt = &nrt;
        if (!instance->configure(configure).ok() || !instance->activate().ok()) {
            std::puts("the gain model does not configure for the publishSnapshots check");
            return 1;
        }
        const std::uint32_t gain = instance->parameters().indexOf(keel::processor::testing::GainModel::kGainId).value_or(0);
        keel::render::AudioFile input;
        input.sampleRate = 48000.0;
        input.resize(2, 2048);
        for (std::int64_t f = 0; f < 2048; ++f) {
            input.channels[0][static_cast<std::size_t>(f)] = 0.001f * static_cast<float>(f % 500);
            input.channels[1][static_cast<std::size_t>(f)] = 0.25f;
        }
        keel::render::Timeline timeline;
        timeline.point(1000, gain, 0.5f);
        keel::render::RenderOptions options;
        options.publishSnapshots = asked == 1;
        keel::render::AudioFile output;
        keel::render::RenderStats stats;
        std::string error;
        if (!keel::render::render(*instance, keel::render::BlockPlan::fixed(256), timeline, options, input, 0, output, stats,
                                  error)) {
            std::printf("a render with publishSnapshots %s fails: %s\n", asked == 1 ? "true" : "false", error.c_str());
            return 1;
        }
        if (!instance->bridge().poll() || instance->bridge().get(gain) != 0.5f) {
            std::printf("a render with publishSnapshots %s left Control nothing new to poll\n", asked == 1 ? "true" : "false");
            return 1;
        }
        rendered[asked] = output.channels[0];
    }
    if (rendered[0] != rendered[1]) {
        std::puts("deprecated RenderOptions::publishSnapshots changes the audio");
        return 1;
    }

    std::puts("deprecated forms compile with the product's defaults and behave as their replacements");
    return 0;
}
