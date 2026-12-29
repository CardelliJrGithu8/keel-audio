#pragma once

#include <keel/processor/testing/gain_model.hpp>

#include <atomic>
#include <cstdint>

// A GainModel whose product plays engine versions `Oldest` to `Current` (Spec::engine, ADR-0054), so
// tests can watch a version travel with the state. It takes its state with the three-argument load,
// as a product with engine versions does, and each version is audible: version N plays the gain's
// output scaled by 1 / N. The version it plays is published to its audio path with the state it
// loads, as High Wired Nerves compiles its version into the patch it hands the audio thread.

namespace keel::processor::testing {

template <std::uint32_t Current, std::uint32_t Oldest>
class VersionedModel : public GainModel {
public:
    [[nodiscard]] static const Spec& spec() {
        static const Spec kSpec = [] {
            Spec spec = GainModel::spec();
            spec.id = "org.keel.testing.versioned-gain";
            spec.name = "Keel Versioned Gain";
            spec.stateSchema = state::Schema{"versioned-gain", 1};
            spec.engine = EngineVersions{Current, Oldest};
            return spec;
        }();
        return kSpec;
    }

    [[nodiscard]] base::Status configure(const Configure& configure) {
        configuredEngine_ = configure.engine;
        playing_.store(configure.engine, std::memory_order_release);
        return GainModel::configure(configure);
    }

    [[nodiscard]] base::Status load(const state::Tree& tree, StateContext context, std::uint32_t engine) {
        ++engineLoads_;
        if (refuseNext_) {
            refuseNext_ = false;
            return base::baseError(base::BaseError::Corrupt, "VersionedModel: refused, as asked");
        }
        KEEL_TRY(GainModel::load(tree, context));
        loadedEngine_ = engine;
        playing_.store(engine, std::memory_order_release); // with the state it loaded, as one handover
        return base::Status::success();
    }

    [[nodiscard]] ProcessStatus process(Block& block) noexcept {
        const ProcessStatus status = GainModel::process(block);
        const std::uint32_t engine = playing_.load(std::memory_order_acquire);
        const float scale = 1.0f / static_cast<float>(engine == 0 ? 1u : engine);
        for (OutputBus& bus : block.outputs) {
            for (std::uint32_t c = 0; c < bus.audio.numChannels(); ++c) {
                float* samples = bus.audio.data(c);
                for (Frames f = 0; f < block.frames; ++f) {
                    samples[f] *= scale;
                }
            }
        }
        return status;
    }

    /// The next load() refuses, changing nothing.
    void refuseNextLoad() noexcept { refuseNext_ = true; }

    [[nodiscard]] std::uint32_t configuredEngine() const noexcept { return configuredEngine_; }
    [[nodiscard]] std::uint32_t loadedEngine() const noexcept { return loadedEngine_; }
    [[nodiscard]] std::uint32_t playing() const noexcept { return playing_.load(std::memory_order_acquire); }
    /// Calls to load(), refused ones included.
    [[nodiscard]] std::uint32_t engineLoads() const noexcept { return engineLoads_; }

private:
    std::uint32_t configuredEngine_ = 0;
    std::uint32_t loadedEngine_ = 0;
    std::uint32_t engineLoads_ = 0;
    std::atomic<std::uint32_t> playing_{0};
    bool refuseNext_ = false;
};

/// A product with a fix shipped as version 2 over its original 1.
using EngineModel = VersionedModel<2, 1>;

static_assert(Model<EngineModel>);
static_assert(EngineVersionedModel<EngineModel>);
static_assert(!EngineVersionedModel<GainModel>);

} // namespace keel::processor::testing
