#pragma once

#include <keel/audio/buffer.hpp>
#include <keel/base/types.hpp>
#include <keel/params/id.hpp>
#include <keel/params/table.hpp>
#include <keel/processor/model.hpp>
#include <keel/spectral/phase_vocoder.hpp>
#include <keel/spectral/stft.hpp>

#include <cstdint>
#include <vector>

// The spectral freeze (ROADMAP M12): an effect that streams its input through the STFT engine
// and, while frozen, replaces every frame by the frame captured when the freeze engaged,
// re-synthesised by the phase vocoder so that the held sound keeps evolving coherently; a pitch
// shift in semitones moves the held (or live) spectrum through peak-region scaling, and the mix
// blends the live frames and the frozen ones in the spectral domain, so the dry path needs no
// separate delay. Unfrozen at full mix the product is the identity delayed by its latency.
//
// Timing: the frame size is fixed (kFftSize) and the latency is kFftSize - 1 (docs/SPECTRAL.md
// §1); parameters are read on the absolute control grid, so a render is bit-identical under
// every block plan. Ring 7 (product); docs/SPECTRAL.md §6.

namespace keel::examples {

class SpectralFreeze : public processor::ModelBase {
public:
    static constexpr params::Id kFreezeId = params::Id::of("freeze.freeze");
    static constexpr params::Id kMixId = params::Id::of("freeze.mix");
    static constexpr params::Id kShiftId = params::Id::of("freeze.shift");
    static constexpr params::Id kGainId = params::Id::of("freeze.gain");

    static constexpr std::uint32_t kFftSize = 2048;
    static constexpr std::uint32_t kHop = 512;
    static constexpr std::uint32_t kMaxChannels = 2;
    static constexpr float kMaxShiftSemitones = 24.0f;
    static constexpr float kMinGainDb = -24.0f;
    static constexpr float kMaxGainDb = 24.0f;
    static constexpr base::Frames kControlInterval = 64;

    [[nodiscard]] static const params::Table& table();
    [[nodiscard]] static const processor::Spec& spec();

    [[nodiscard]] base::Status configure(const processor::Configure& configure);
    void reset() noexcept;
    [[nodiscard]] base::Frames latency() const noexcept { return kFftSize - 1; }
    [[nodiscard]] processor::ProcessStatus process(processor::Block& block) noexcept;

    [[nodiscard]] bool frozen() const noexcept { return frozen_; }
    [[nodiscard]] const spectral::Stft& stft() const noexcept { return stft_; }

private:
    struct Channel {
        spectral::PhaseVocoder vocoder;
        std::vector<float> magnitude;
        std::vector<float> frequency;
        std::vector<float> heldMagnitude;
        std::vector<float> heldFrequency;
        std::vector<float> heldPhase;
        std::vector<float> shiftedMagnitude;
        std::vector<float> shiftedFrequency;
        std::vector<float> shiftedPhase;
        std::vector<std::uint32_t> shiftedFrom; ///< per shifted bin, the bin whose synthesis phase it continues
        std::vector<std::uint32_t> shiftedTo;   ///< per analysed bin, where it landed, so merged lobes keep one phase
        std::vector<dsp::Complex> wet;
        bool captured = false;
    };

    static void handleFrame(void* context, std::uint32_t channel, std::span<dsp::Complex> bins) noexcept;
    void applyControls(float freeze, float mix, float shiftSemitones, float gainDb) noexcept;

    spectral::Stft stft_;
    std::vector<Channel> channels_;
    std::vector<float> scratch_; ///< the gain lane for the block
    bool frozen_ = false;
    float mix_ = 1.0f;
    float ratio_ = 1.0f;
    std::uint32_t freezeIndex_ = 0;
    std::uint32_t mixIndex_ = 0;
    std::uint32_t shiftIndex_ = 0;
    std::uint32_t gainIndex_ = 0;
};

static_assert(processor::Model<SpectralFreeze>);

/// Registers "keel.SpectralFreeze" with the render registry so keel-render can render it.
void registerSpectralFreeze();

} // namespace keel::examples
