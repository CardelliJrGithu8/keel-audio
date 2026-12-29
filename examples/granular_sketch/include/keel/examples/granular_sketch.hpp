#pragma once

#include <keel/audio/buffer.hpp>
#include <keel/base/types.hpp>
#include <keel/grains/engine.hpp>
#include <keel/grains/source.hpp>
#include <keel/params/id.hpp>
#include <keel/params/table.hpp>
#include <keel/processor/model.hpp>

#include <cstdint>
#include <memory>
#include <vector>

// The granular sketch (ROADMAP M12): an effect that granulates its live input. The input is
// written into a grains::LiveRing and one scheduler stream reads a cloud of grains from a
// distance behind the write head (density, size, pitch and its randomisation, spray, reverse
// probability, window, pan spread); a freeze stops writing the ring, so the cloud keeps reading
// the last seconds of input as a held snapshot. The wet cloud is mixed with the dry signal read
// back from the ring, so the product works in place without a dry copy.
//
// Timing: stream controls are read on the absolute control grid (interval 32) and the engine
// renders one grid segment per call, so a render is bit-identical under every block plan and,
// through the engine's partitions, for every worker count (docs/GRAINS.md §6). Latency 0.

namespace keel::examples {

class GranularSketch : public processor::ModelBase {
public:
    static constexpr params::Id kDensityId = params::Id::of("sketch.density");
    static constexpr params::Id kSizeId = params::Id::of("sketch.size");
    static constexpr params::Id kPitchId = params::Id::of("sketch.pitch");
    static constexpr params::Id kPitchRandomId = params::Id::of("sketch.pitchRandom");
    static constexpr params::Id kSprayId = params::Id::of("sketch.spray");
    static constexpr params::Id kDelayId = params::Id::of("sketch.delay");
    static constexpr params::Id kReverseId = params::Id::of("sketch.reverse");
    static constexpr params::Id kWindowId = params::Id::of("sketch.window");
    static constexpr params::Id kShapeId = params::Id::of("sketch.shape");
    static constexpr params::Id kPanRandomId = params::Id::of("sketch.panRandom");
    static constexpr params::Id kFreezeId = params::Id::of("sketch.freeze");
    static constexpr params::Id kMixId = params::Id::of("sketch.mix");
    static constexpr params::Id kGainId = params::Id::of("sketch.gain");

    static constexpr base::Frames kControlInterval = 32;
    static constexpr std::uint32_t kMaxChannels = 2;
    static constexpr std::uint32_t kMaxGrains = 1024;
    static constexpr float kRingSeconds = 4.0f;
    static constexpr std::uint64_t kSeed = 0x9e3779b97f4a7c15ull;

    [[nodiscard]] static const params::Table& table();
    [[nodiscard]] static const processor::Spec& spec();

    GranularSketch();
    [[nodiscard]] base::Status configure(const processor::Configure& configure);
    void reset() noexcept;
    [[nodiscard]] processor::ProcessStatus process(processor::Block& block) noexcept;

    [[nodiscard]] const grains::GrainEngine& engine() const noexcept { return engine_; }
    [[nodiscard]] bool frozen() const noexcept { return frozen_; }

private:
    void applyControls(const float* values) noexcept;

    grains::GrainEngine engine_;
    grains::LiveRing ring_;
    std::int64_t headFrame_ = 0; ///< the engine frame the ring's write head corresponds to
    double sampleRate_ = 48000.0;
    std::uint32_t channels_ = 0;
    bool frozen_ = false;
    float mix_ = 1.0f;
    std::vector<float> gainDb_; ///< the gain lane rendered for the block
    std::uint32_t indices_[13] = {};
};

static_assert(processor::Model<GranularSketch>);

/// Registers "keel.GranularSketch" with the render registry so keel-render can render it.
void registerGranularSketch();

} // namespace keel::examples
