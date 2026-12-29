#pragma once

#include <keel/audio/ops.hpp>
#include <keel/dsp/rng.hpp>
#include <keel/params/table.hpp>
#include <keel/processor/model.hpp>
#include <keel/render/registry.hpp>

#include <cstdint>

// White noise hashed from the absolute frame position (ported from Substrate's noise example):
// the model of determinism rule "randomness comes from a derived, counter-based generator, never
// from shared mutable state" (docs/ARCHITECTURE.md §16). The sample at absolute frame p of
// channel c is level * bipolar(derive(seed, c, p, 0)), a pure function of the position, so the
// output is invariant under every block plan, zero-length call and start position.
//
// Controls: `level` (peak amplitude, default 0.5, clamped to [0, 1]); `seed` (default 1).

namespace keel::render::examples {

using Frames = base::Frames;

class NoiseModel : public processor::ModelBase {
public:
    static constexpr double kDefaultLevel = 0.5;
    static constexpr double kMaxSeed = 9007199254740992.0;
    static constexpr std::uint32_t kPurpose = 0;

    [[nodiscard]] static const params::Table& table() {
        static const params::Table kTable = params::Table::Builder().build();
        return kTable;
    }

    [[nodiscard]] static const processor::Spec& spec() {
        static constexpr audio::ChannelLayout kLayouts[] = {audio::ChannelLayout::stereo(), audio::ChannelLayout::mono(),
                                                            audio::ChannelLayout::discrete(4)};
        static constexpr processor::BusSpec kBuses[] = {
            processor::BusSpec{"out", processor::BusDirection::Output, processor::BusKind::Main,
                               std::span<const audio::ChannelLayout>(kLayouts), false, processor::BusSpec::kNoPair},
        };
        static const processor::Spec kSpec = [] {
            processor::Spec spec;
            spec.id = "org.keel.examples.noise";
            spec.name = "Keel Noise";
            spec.vendor = "Keel";
            spec.version = processor::Version{1, 0, 0};
            // A generator, not an instrument: it takes no notes, and an instrument category with no
            // note input is a plug-in Ableton Live refuses to create (processor::isValid).
            spec.categories = processor::CategoryAudioEffect | processor::CategoryUtility;
            spec.buses = std::span<const processor::BusSpec>(kBuses);
            spec.parameters = &table();
            spec.stateSchema = state::Schema{"noise", 1};
            return spec;
        }();
        return kSpec;
    }

    explicit NoiseModel(const ControlMap& controls = {}) noexcept
        : level_(static_cast<float>(controlValue(controls, "level", kDefaultLevel, 0.0, 1.0))),
          seed_(static_cast<std::uint64_t>(controlValue(controls, "seed", 1.0, 0.0, kMaxSeed))) {}

    [[nodiscard]] base::Status configure(const processor::Configure& configure) {
        static_cast<void>(configure);
        return base::Status::success();
    }

    [[nodiscard]] processor::ProcessStatus process(processor::Block& block) noexcept {
        if (block.outputs.empty()) {
            return processor::ProcessStatus::Error;
        }
        audio::View<float> out = block.outputs[0].audio;
        for (std::uint32_t c = 0; c < out.numChannels(); ++c) {
            float* dst = out.data(c);
            for (Frames f = 0; f < block.frames; ++f) {
                const auto position = static_cast<std::uint64_t>(block.position + static_cast<base::SamplePosition>(f));
                dst[f] = level_ * dsp::Rng::bipolar(dsp::Rng::derive(seed_, c, position, kPurpose));
            }
        }
        return processor::ProcessStatus::Continue;
    }

    [[nodiscard]] float level() const noexcept { return level_; }
    [[nodiscard]] std::uint64_t seed() const noexcept { return seed_; }

private:
    float level_;
    std::uint64_t seed_;
};

static_assert(processor::Model<NoiseModel>);

} // namespace keel::render::examples
