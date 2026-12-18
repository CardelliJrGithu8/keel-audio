#pragma once

#include <keel/audio/layout.hpp>
#include <keel/params/spec.hpp>
#include <keel/params/table.hpp>
#include <keel/processor/model.hpp>
#include <keel/state/tree.hpp>

#include <cstdint>
#include <span>
#include <vector>

// A probe Model for the sidechain contract (docs/adr/0049-sidechain-inputs.md): a main input, an
// optional sidechain input and a main output. It adds the sidechain to the main path, so silence on
// the sidechain is audible as "the main signal, unchanged", and it records what each block's
// sidechain bus looked like, so a test can ask what the contract delivered rather than infer it.
//
// It reads the sidechain without branching on its width, which is the point of the contract, and it
// survives non-finite samples on it (rule 7): a NaN or infinity is counted, replaced by zero for the
// block's arithmetic, and leaves no state behind.

namespace keel::processor::testing {

class SidechainModel : public ModelBase {
public:
    static constexpr params::Id kAmountId = params::Id::of("sidechain.amount");

    /// What the model saw on the sidechain bus in the last block it processed.
    struct Seen {
        bool active = false;              ///< InputBus::active, the configured activation
        std::uint32_t channels = 0;       ///< the view's channel count
        ConstantMask constantMask = 0;
        std::uint32_t nonFinite = 0;      ///< non-finite samples in the block
        float firstSample = 0.0f;         ///< channel 0, frame 0 (0 when the block had no frames)
        float absoluteSum = 0.0f;         ///< sum of |sample| over every channel and frame
    };

    [[nodiscard]] static const params::Table& table() {
        static const params::Table kTable = [] {
            params::Table::Builder builder;
            builder.group("Sidechain");
            builder.add(params::Spec{.id = kAmountId,
                                     .name = "Amount",
                                     .shortName = "Amt",
                                     .unit = "",
                                     .mapping = params::Mapping::linear(0.0f, 1.0f),
                                     .defaultPlain = 1.0f,
                                     .smoothing = {params::Smoothing::None, 0.0f},
                                     .flags = params::Automatable});
            return builder.build();
        }();
        return kTable;
    }

    [[nodiscard]] static const Spec& spec() {
        static constexpr audio::ChannelLayout kLayouts[] = {audio::ChannelLayout::stereo(), audio::ChannelLayout::mono()};
        static constexpr BusSpec kBuses[] = {
            BusSpec{"in", BusDirection::Input, BusKind::Main, std::span<const audio::ChannelLayout>(kLayouts), false,
                    BusSpec::kNoPair},
            BusSpec{"sidechain", BusDirection::Input, BusKind::Sidechain, std::span<const audio::ChannelLayout>(kLayouts),
                    true, BusSpec::kNoPair},
            BusSpec{"out", BusDirection::Output, BusKind::Main, std::span<const audio::ChannelLayout>(kLayouts), false, 0},
        };
        static const Spec kSpec = [] {
            Spec spec;
            spec.id = "org.keel.testing.sidechain";
            spec.name = "Keel Sidechain Probe";
            spec.vendor = "Keel";
            spec.version = Version{1, 0, 0};
            spec.categories = CategoryAudioEffect | CategoryDynamics;
            spec.capabilities = CapabilityInPlace;
            spec.buses = std::span<const BusSpec>(kBuses);
            spec.parameters = &table();
            spec.stateSchema = state::Schema{"sidechain", 1};
            spec.controlInterval = 32;
            return spec;
        }();
        return kSpec;
    }

    [[nodiscard]] base::Status configure(const Configure& configure) {
        amountIndex_ = table().indexOf(kAmountId).value_or(0);
        // The lane is rendered per sample, never read as "the block's last value": that would make
        // the output depend on where the host cut the block (RS-12b).
        amount_.assign(configure.maxFrames, 1.0f);
        return base::Status::success();
    }

    void reset() noexcept { seen_ = Seen{}; }

    [[nodiscard]] ProcessStatus process(Block& block) noexcept {
        ++blocks_;
        if (block.inputs.size() < 2 || block.outputs.empty()) {
            return ProcessStatus::Error;
        }
        const InputBus& main = block.inputs[0];
        const InputBus& side = block.inputs[1];
        audio::View<float> out = block.outputs[0].audio;
        const Frames frames = block.frames;
        block.lane(amountIndex_).render(std::span<float>(amount_.data(), frames));

        Seen seen;
        seen.active = side.active;
        seen.channels = side.audio.numChannels();
        seen.constantMask = side.constantMask;
        seen.firstSample = seen.channels > 0 && frames > 0 ? side.audio.at(0, 0) : 0.0f;

        for (std::uint32_t c = 0; c < out.numChannels(); ++c) {
            const float* const dry = c < main.audio.numChannels() ? main.audio.data(c) : nullptr;
            // No branch on the sidechain's width: the contract guarantees the configured channels.
            const float* const key = c < side.audio.numChannels() ? side.audio.data(c) : nullptr;
            float* const destination = out.data(c);
            for (Frames f = 0; f < frames; ++f) {
                const float keyed = key != nullptr ? key[f] : 0.0f;
                // Rule 7: the instance does not sanitise input audio, so a model that reads a
                // sidechain must survive what a host sends and keep no poisoned state.
                const bool finite = keyed - keyed == 0.0f;
                seen.nonFinite += finite ? 0u : 1u;
                const float safe = finite ? keyed : 0.0f;
                seen.absoluteSum += safe < 0.0f ? -safe : safe;
                destination[f] = (dry != nullptr ? dry[f] : 0.0f) + amount_[f] * safe;
            }
        }
        seen_ = seen;
        return ProcessStatus::Continue;
    }

    void save(state::Tree& tree, StateContext) const { tree.set("blocks", static_cast<std::int64_t>(blocks_)); }
    [[nodiscard]] base::Status load(const state::Tree&, StateContext) { return base::Status::success(); }

    [[nodiscard]] const Seen& seen() const noexcept { return seen_; }
    [[nodiscard]] std::uint64_t blocks() const noexcept { return blocks_; }

private:
    std::uint32_t amountIndex_ = 0;
    std::vector<float> amount_; ///< the amount lane rendered for the block, one value per frame
    std::uint64_t blocks_ = 0;
    Seen seen_{};
};

static_assert(Model<SidechainModel>);

} // namespace keel::processor::testing
