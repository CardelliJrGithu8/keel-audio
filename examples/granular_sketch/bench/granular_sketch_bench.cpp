// Granular sketch: the whole product per block at a light and a dense cloud, and frozen.

#include <keel/bench/bench.hpp>
#include <keel/examples/granular_sketch.hpp>
#include <keel/processor/testing/host.hpp>

#include <cmath>

using namespace keel;
using keel::examples::GranularSketch;

namespace {

struct Link final : processor::HostLink {};

struct Rig {
    const base::NonRealtime nrt;
    Link link;
    processor::testing::Host host;
    base::SamplePosition position = 0;

    Rig() : host(nrt, processor::Instance::create<GranularSketch>(nrt, link), 1024) {
        static_cast<void>(host.configure(48000.0, 512));
        audio::View<float> in = host.input();
        for (std::uint32_t c = 0; c < in.numChannels(); ++c) {
            float* data = in.data(c);
            for (std::uint32_t i = 0; i < 512; ++i) {
                data[i] = 0.4f * std::sin(0.043f * static_cast<float>(i)) + 0.2f * std::sin(0.29f * static_cast<float>(i));
            }
        }
    }
    void set(params::Id id, float plain) {
        const std::uint32_t index = host.instance().parameters().indexOf(id).value_or(0);
        host.pushAutomation(0, index, plain);
    }
    void run() noexcept {
        static_cast<void>(host.process(512, position));
        position += 512;
    }
    void warm(int blocks) {
        for (int i = 0; i < blocks; ++i) {
            run();
        }
    }
};

} // namespace

/// The product with no grains at all: what the engine's block loop, the sources and the
/// product's own passes cost before the first grain.
KEEL_BENCH(granular_sketch_no_grains_2x512) {
    Rig rig;
    rig.set(GranularSketch::kDensityId, 0.0f);
    rig.warm(60);
    state.setFrames(512).setSampleRate(48000.0);
    state.measure([&]() noexcept { rig.run(); });
}

KEEL_BENCH(granular_sketch_light_cloud_2x512) {
    Rig rig;
    rig.set(GranularSketch::kDensityId, 40.0f);
    rig.set(GranularSketch::kSizeId, 80.0f);
    rig.warm(60);
    state.setFrames(512).setSampleRate(48000.0);
    state.measure([&]() noexcept { rig.run(); });
}

KEEL_BENCH(granular_sketch_dense_cloud_2x512) {
    Rig rig;
    rig.set(GranularSketch::kDensityId, 500.0f);
    rig.set(GranularSketch::kSizeId, 400.0f); // ~200 grains alive
    rig.set(GranularSketch::kPitchRandomId, 7.0f);
    rig.set(GranularSketch::kReverseId, 0.3f);
    rig.warm(80);
    state.setFrames(512).setSampleRate(48000.0);
    state.measure([&]() noexcept { rig.run(); });
}

KEEL_BENCH(granular_sketch_frozen_dense_cloud_2x512) {
    Rig rig;
    rig.set(GranularSketch::kDensityId, 500.0f);
    rig.set(GranularSketch::kSizeId, 400.0f);
    rig.warm(80);
    rig.set(GranularSketch::kFreezeId, 1.0f);
    rig.warm(4);
    state.setFrames(512).setSampleRate(48000.0);
    state.measure([&]() noexcept { rig.run(); });
}
