#pragma once

#include <keel/base/types.hpp>

#include <cstdint>
#include <string>
#include <vector>

// How a render is cut into process() calls (ported from Substrate's offline host, ADR-0017).
// Block-partition tests render the same scenario under several plans and require identical
// output (docs/REALTIME_SAFETY.md RS-12b).
//
// A Sequence entry of 0 means one zero-length process() call that does not advance the position;
// it is the only kind that may produce zero-length blocks.

namespace keel::render {

using Frames = base::Frames;

struct BlockPlan {
    enum class Kind : std::uint8_t { Fixed, Sequence, Random, Pathological };
    Kind kind = Kind::Fixed;
    Frames size = 512;              ///< Fixed
    std::vector<Frames> sizes;      ///< Sequence, cycled; entries may be 0
    Frames minSize = 1;             ///< Random
    Frames maxSize = 512;           ///< Random and Pathological (alternates 1 and maxSize)
    std::uint64_t seed = 1;         ///< Random

    [[nodiscard]] static BlockPlan fixed(Frames size) {
        BlockPlan plan;
        plan.kind = Kind::Fixed;
        plan.size = size;
        return plan;
    }
    [[nodiscard]] static BlockPlan sequence(std::vector<Frames> sizes) {
        BlockPlan plan;
        plan.kind = Kind::Sequence;
        plan.sizes = std::move(sizes);
        return plan;
    }
    [[nodiscard]] static BlockPlan random(Frames minSize, Frames maxSize, std::uint64_t seed = 1) {
        BlockPlan plan;
        plan.kind = Kind::Random;
        plan.minSize = minSize;
        plan.maxSize = maxSize;
        plan.seed = seed;
        return plan;
    }
    [[nodiscard]] static BlockPlan pathological(Frames maxSize) {
        BlockPlan plan;
        plan.kind = Kind::Pathological;
        plan.maxSize = maxSize;
        return plan;
    }

    /// Checks sizes against [1, maxFrames]; a Sequence may also contain 0 entries but needs at
    /// least one non-zero entry (otherwise a render could never finish). False with a message
    /// when the plan is unusable.
    [[nodiscard]] bool validate(Frames maxFrames, std::string& error) const;
    [[nodiscard]] std::string describe() const;
};

/// Produces the block sizes of a plan one at a time. Non-realtime helper.
class BlockSequence {
public:
    explicit BlockSequence(BlockPlan plan);

    /// Next block size, never larger than `remaining`; 0 when nothing remains. For a Sequence
    /// plan a 0 entry yields 0 while frames remain: the caller performs one zero-length call
    /// and asks again.
    [[nodiscard]] Frames next(std::int64_t remaining) noexcept;
    void reset() noexcept;

private:
    BlockPlan plan_;
    std::size_t index_ = 0;
    std::uint64_t rngState_ = 0;
    bool toggle_ = false;
};

} // namespace keel::render
