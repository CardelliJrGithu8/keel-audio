#pragma once

#include <keel/base/assert.hpp>
#include <keel/base/types.hpp>

#include <bit>
#include <cstdint>

// Walks one block as a sequence of segments that never cross a control-tick boundary
// (docs/ARCHITECTURE.md §6, docs/REALTIME_SAFETY.md RS-12b). Ported from Substrate's core module
// (ADR-0017) with Keel's frame types (ADR-0018): positions are signed 64-bit, lengths unsigned.
//
// Let P = controlPeriod (a power of two >= 1), a = blockStart, b = a + numFrames.
//
// Segment rules (all follow from the floor arithmetic in next()):
// - Leading partial segment: when a is not a multiple of P the first segment has
//   beginsOnTick == false and length == P - (a mod P), or less when the block is shorter. It is
//   the ONLY segment of a block that can have beginsOnTick == false.
// - Middle segments have length exactly P and beginsOnTick == true.
// - The last segment ends at b; its length may be < P; beginsOnTick is true iff its start is
//   aligned. A single-segment block may be partial at both ends.
// - numFrames == 0 yields no segments at all. numFrames == 1 yields exactly one segment.
// - P == 1 makes every segment length 1 with beginsOnTick == true and tickIndex == position.
// - Segment count for numFrames > 0: floor((b - 1) / P) - floor(a / P) + 1.
// - Negative positions are handled exactly: tickIndex == floor(position / P) and
//   beginsOnTick == ((position mod P) == 0) with a non-negative remainder.
// - next() returns false once the block is exhausted and keeps returning false, leaving `out`
//   untouched.
//
// GUARANTEE, for any partition of [a, b) into blocks (zero-length blocks included): the positions
// at which segments with beginsOnTick == true start are exactly the multiples of P in [a, b); every
// segment lies inside one tick cell and its tickIndex is that cell; the segment sequence is the
// common refinement of the tick partition and the block partition, so the only partition-dependent
// boundaries are unaligned block starts.
//
// SEGMENT SPLIT RULE for engines: for any segment [x, y) inside cell k, the output must equal the
// corresponding frames of processing the whole cell in one call. Per-frame state is a function of
// the absolute position and of the state established at tick k, never of x, y or `length`.
// Control-rate state advances by P per tick (or is recomputed from tickIndex / position).
//
// Threads: realtime. constexpr, noexcept, trivially copyable, no allocation.

namespace keel::processor {

using Frames = base::Frames;
using SampleIndex = base::SamplePosition;

// C++20 guarantees two's complement integers and arithmetic right shift of negative values, which
// is what makes `x & (P - 1)` and `x >> log2(P)` exact floor operations for negative x.
static_assert((-1 >> 1) == -1 && (-1 & 31) == 31, "C++20 arithmetic shift / two's complement required");

/// One tick-aligned piece of a block. `start` is relative to the block the iterator was built for.
struct TickSegment {
    Frames start = 0;           ///< offset within the block
    Frames length = 0;          ///< 1 .. controlPeriod (never 0: empty blocks yield no segments)
    SampleIndex position = 0;   ///< absolute position of the segment start: blockStart + start
    std::int64_t tickIndex = 0; ///< floor(position / controlPeriod), exact for negative positions
    bool beginsOnTick = false;  ///< position is a multiple of controlPeriod

    /// One past the last frame of the segment, relative to the block.
    [[nodiscard]] constexpr Frames end() const noexcept { return start + length; }
};

class TickIterator {
public:
    using Segment = TickSegment;

    /// Preconditions: controlPeriod is a power of two >= 1; blockStart + numFrames does not overflow.
    constexpr TickIterator(SampleIndex blockStart, Frames numFrames, Frames controlPeriod) noexcept
        : blockStart_(blockStart), cursor_(blockStart), end_(blockStart + static_cast<SampleIndex>(numFrames)),
          mask_(static_cast<std::int64_t>(controlPeriod > 0 ? controlPeriod : 1) - 1),
          shift_(std::countr_zero(static_cast<std::uint32_t>(controlPeriod > 0 ? controlPeriod : 1))) {
        KEEL_EXPECT(controlPeriod >= 1 && (controlPeriod & (controlPeriod - 1)) == 0);
    }

    /// Fills `out` with the next segment and returns true, or returns false (leaving `out`
    /// untouched) when the block is exhausted. Idempotent after exhaustion.
    [[nodiscard]] constexpr bool next(Segment& out) noexcept {
        if (cursor_ >= end_) {
            return false;
        }
        const std::int64_t phase = cursor_ & mask_;      // 0 .. P-1, exact for negative cursor_
        const std::int64_t toTick = (mask_ + 1) - phase; // frames until the next multiple of P
        const std::int64_t remaining = end_ - cursor_;
        const std::int64_t length = toTick < remaining ? toTick : remaining;
        out.start = static_cast<Frames>(cursor_ - blockStart_);
        out.length = static_cast<Frames>(length);
        out.position = cursor_;
        out.tickIndex = cursor_ >> shift_; // arithmetic shift == floorDiv
        out.beginsOnTick = (phase == 0);
        cursor_ += length;
        return true;
    }

    /// The control period the iterator was built with.
    [[nodiscard]] constexpr Frames controlPeriod() const noexcept { return static_cast<Frames>(mask_ + 1); }

private:
    SampleIndex blockStart_;
    SampleIndex cursor_;
    SampleIndex end_;
    std::int64_t mask_;
    int shift_;
};

} // namespace keel::processor
