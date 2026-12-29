#pragma once

#include <keel/base/result.hpp>

#include <array>
#include <cstdint>

// The partition scheme of a convolver (docs/CONVOLUTION.md §1): a direct head of `head` taps
// computed in the time domain (zero latency), then levels of uniformly partitioned frequency
// domain delay lines whose partition size grows by four from one level to the next, three
// partitions per level. That ratio keeps every level's first partition at an impulse offset of
// at least its own size, so a level's chunk job, started the moment its input chunk completes,
// is needed no earlier than the same instant: every level runs synchronously inside the block
// its chunk completes in, and the output is a function of absolute input positions only.
//
// Offsets: level 0 starts at `head` with size `head`; level k starts where level k - 1 ends.
// The last level takes the rest of the impulse response (partition size capped at
// `maxPartition`). An engine and an impulse response agree when their schemes are equal.

namespace keel::conv {

struct Level {
    std::uint32_t size = 0;       ///< partition size in frames (the chunk size, FFT size 2 * size)
    std::uint32_t offset = 0;     ///< impulse offset of the level's first partition
    std::uint32_t partitions = 0; ///< partitions in the level
};

class Scheme {
public:
    static constexpr std::uint32_t kMaxLevels = 10;
    static constexpr std::uint32_t kPartitionsPerLevel = 3;
    static constexpr std::uint32_t kRatio = 4;

    /// The standard scheme for impulse responses up to `maxLength` frames: head `head` (a power
    /// of two, 16..4096), partition sizes head, 4 head, 16 head ... capped at `maxPartition`.
    [[nodiscard]] static Scheme standard(std::uint32_t head, std::uint32_t maxLength, std::uint32_t maxPartition = 16384);

    [[nodiscard]] std::uint32_t head() const noexcept { return head_; }
    [[nodiscard]] std::uint32_t maxLength() const noexcept { return maxLength_; }
    [[nodiscard]] std::uint32_t levelCount() const noexcept { return levels_; }
    [[nodiscard]] const Level& level(std::uint32_t index) const noexcept { return levelsArray_[index < levels_ ? index : 0]; }
    /// Frames the scheme covers: head + every level.
    [[nodiscard]] std::uint32_t coverage() const noexcept;
    [[nodiscard]] base::Status validate() const noexcept;
    [[nodiscard]] bool operator==(const Scheme& other) const noexcept;
    [[nodiscard]] bool operator!=(const Scheme& other) const noexcept { return !(*this == other); }

private:
    std::uint32_t head_ = 0;
    std::uint32_t maxLength_ = 0;
    std::uint32_t levels_ = 0;
    std::array<Level, kMaxLevels> levelsArray_{};
};

} // namespace keel::conv
