#pragma once

#include <keel/audio/buffer.hpp>
#include <keel/base/types.hpp>
#include <keel/dsp/conversions.hpp>
#include <keel/dsp/filters.hpp>
#include <keel/dsp/oscillator.hpp>
#include <keel/params/id.hpp>
#include <keel/params/table.hpp>
#include <keel/processor/model.hpp>

#include <cstdint>
#include <vector>

// The reference chain (ROADMAP M3): oscillator -> gain -> filter -> output, written as a plain
// processor::Model so that every framework rule can be verified on a product-shaped example.
// The chain is free-running (notes are ignored); its six parameters are driven through the
// ADR-0007 pipeline and read from lanes: control-rate values at every segment start (frequency,
// cutoff, resonance, waveform, filter mode) and the gain per sample, so gain ramps are
// sample-accurate and every other change lands on the absolute control grid. Because each stage
// advances one sample per frame and the grid is absolute, a render is bit-identical for every
// block plan and in every render mode (verified in tests/reference_chain_test.cpp).
//
// Signal path per sample: s = oscillator.tick(); s *= dbToGain(gainLane[f]); s = svf(s).<mode>;
// the same signal goes to every output channel. Ring 7 (product); docs/DSP_DESIGN.md §5.

namespace keel::examples {

using Frames = base::Frames;

class ReferenceChain : public processor::ModelBase {
public:
    enum class FilterMode : std::uint8_t { Off, LowPass, BandPass, HighPass };

    static constexpr params::Id kWaveformId = params::Id::of("chain.waveform");
    static constexpr params::Id kFrequencyId = params::Id::of("chain.frequency");
    static constexpr params::Id kGainId = params::Id::of("chain.gain");
    static constexpr params::Id kCutoffId = params::Id::of("chain.cutoff");
    static constexpr params::Id kResonanceId = params::Id::of("chain.resonance");
    static constexpr params::Id kModeId = params::Id::of("chain.mode");

    static constexpr float kMinFrequency = 20.0f;
    static constexpr float kMaxFrequency = 20000.0f;
    static constexpr float kMinGainDb = -60.0f;
    static constexpr float kMaxGainDb = 12.0f;
    static constexpr float kMinQ = 0.5f;
    static constexpr float kMaxQ = 10.0f;
    static constexpr Frames kControlInterval = 32;

    /// The parameter table (built once, at first use, on the calling thread).
    [[nodiscard]] static const params::Table& table();
    [[nodiscard]] static const processor::Spec& spec();

    [[nodiscard]] base::Status configure(const processor::Configure& configure);
    void reset() noexcept;
    [[nodiscard]] processor::ProcessStatus process(processor::Block& block) noexcept;

    [[nodiscard]] double sampleRate() const noexcept { return sampleRate_; }
    [[nodiscard]] const dsp::PolyBlepOscillator& oscillator() const noexcept { return oscillator_; }
    [[nodiscard]] const dsp::Svf& filter() const noexcept { return filter_; }

private:
    void applyControls(float waveform, float hz, float cutoff, float q, float mode) noexcept;

    double sampleRate_ = 48000.0;
    dsp::PolyBlepOscillator oscillator_;
    dsp::Svf filter_;
    FilterMode mode_ = FilterMode::LowPass;
    std::vector<float> gainDb_; ///< the gain lane rendered for the block, in dB
    std::uint32_t waveformIndex_ = 0;
    std::uint32_t frequencyIndex_ = 0;
    std::uint32_t gainIndex_ = 0;
    std::uint32_t cutoffIndex_ = 0;
    std::uint32_t resonanceIndex_ = 0;
    std::uint32_t modeIndex_ = 0;
};

static_assert(processor::Model<ReferenceChain>);

/// Registers "keel.ReferenceChain" with the render registry so keel-render can render it.
void registerReferenceChain();

} // namespace keel::examples
