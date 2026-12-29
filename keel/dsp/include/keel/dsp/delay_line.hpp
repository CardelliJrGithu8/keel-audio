#pragma once

// Power-of-two ring delay line with policy-selected fractional interpolation
// (keel/dsp/interpolation.hpp). One writer and one reader, both on the same thread: the
// line is a plain value owned by whatever prepares the audio path.
//
// Read convention (the whole contract of this type):
//
//     line.write(x);                  // x becomes the newest sample
//     const float y = line.read(d);   // y is the sample written d writes ago
//
// `head` counts writes since allocate()/clear(); after the write at head - 1 the ring holds the
// absolute frames [head - capacity, head - 1]. read(d) evaluates the position head - 1 - d, so
// read(0) would be the sample just written, read(1) the one before it, and so on.
//
// Why delays are clamped to [minDelay(), maxDelay()]:
//
//   * An N-tap policy reads taps [i - TapsBefore, i + TapsAfter] around
//     i = floor(head - 1 - d) = head - 1 - ceil(d). For d < TapsAfter the upper taps sit at
//     absolute frames >= head, i.e. slots the ring has not written yet. They are finite
//     (allocate() zero-fills and clear() re-zeros) but they hold the *oldest* samples in the
//     ring, and the kernel multiplies them by non-zero weights, so the output would be wrong
//     rather than merely inexact. minDelay() = Interp::TapsAfter is the smallest delay with
//     ceil(d) >= TapsAfter, i.e. the smallest whose highest tap is at head - 1 or older.
//   * Symmetrically, for d > capacity - 1 - TapsBefore the lowest tap is older than the ring
//     holds and would alias onto a newer sample. maxDelay() = capacity - 1 - TapsBefore is an
//     integer, so ceil(d) <= maxDelay too and the lowest tap stays at head - capacity or newer.
//
// allocate(nrt, maxDelayFrames) sizes the ring so that the requested maximum delay is always
// reachable: capacity = nextPowerOfTwo(maxDelayFrames + 1 + TapsBefore + TapsAfter), at least 16.
//
// Head arithmetic: `head` is std::uint64_t (2^64 writes is 12 million years at 48 kHz, and the
// wrap is seamless anyway because 2^64 is a multiple of every power-of-two capacity). The delay
// is split into an integer part and a float fraction *before* any position is formed, and the
// index is computed with modular unsigned arithmetic. An absolute position is never formed as a
// double, so precision does not decay after 2^24 frames (5.8 minutes at 48 kHz).
//
// Thread role: allocate() is non-real-time and is the only allocating member; write(), read(),
// clear() and every accessor are real-time safe (noexcept, allocation-free, no locks, loop
// bounds bounded by the capacity).

#include <keel/base/assert.hpp>
#include <keel/base/platform.hpp>
#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/dsp/types.hpp>
#include <keel/dsp/interpolation.hpp>
#include <keel/dsp/math.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace keel::dsp {

/// Interpolating ring delay line. `Interp` is an interpolation policy instance
/// (interp::Linear, interp::Hermite4, interp::Sinc8, interp::Sinc16, or any type exposing
/// `static constexpr int TapsBefore/TapsAfter` and
/// `float readWrapped(const float*, std::uint32_t, std::int64_t, float) const noexcept`).
/// The policy is held by value because the sinc policies carry a pointer to a SincTable the
/// owner built off the audio thread.
template <class Interp>
class DelayLine {
public:
    using Interpolator = Interp;

    /// Smallest ring the line ever allocates, whatever the requested delay.
    static constexpr Frames kMinCapacity = 16;
    /// Largest ring the line will allocate (4 GiB of float samples); larger requests are
    /// rejected with OutOfCapacity instead of asking the allocator for something absurd.
    static constexpr Frames kMaxCapacity = Frames{1} << 30;

    /// Stores the policy instance. Allocates nothing: the line is unusable until allocate()
    /// succeeds. Sinc policies have no default constructor, so they must be passed explicitly:
    ///     DelayLine<interp::Sinc16> line{interp::Sinc16{table}};
    explicit DelayLine(Interp interp = Interp{}) noexcept : interp_(interp) {}

    /// Sizes the ring so every delay in [minDelay(), maxDelayFrames] is readable, zero-fills it
    /// and resets the head. Non-real-time: this is the only member that allocates, so it takes the
    /// token (docs/REALTIME_SAFETY.md L1), and calling it inside a keel::testing::RealtimeProbe is
    /// a counted violation.
    ///
    /// Returns InvalidArgument for maxDelayFrames <= 0 and OutOfCapacity when the rounded
    /// capacity would exceed kMaxCapacity. On failure the line is left untouched.
    /// Capacity = nextPowerOfTwo(maxDelayFrames + 1 + TapsBefore + TapsAfter), minimum 16.
    keel::base::Status allocate(const keel::base::NonRealtime&, Frames maxDelayFrames)
    {
        return allocateRing(maxDelayFrames);
    }

    /// allocate() without the token, as it was before 2026-09-16; kept for one release (docs/SDK.md §5).
    KEEL_DEPRECATED("pass a keel::base::NonRealtime token: allocate(nrt, maxDelayFrames)")
    keel::base::Status allocate(Frames maxDelayFrames)
    {
        return allocateRing(maxDelayFrames);
    }

    /// Appends one sample and advances the head. Precondition: allocate() succeeded.
    /// Real-time safe.
    void write(float x) noexcept
    {
        KEEL_EXPECT(capacity_ > 0);
        buf_[static_cast<std::size_t>(head_ & static_cast<std::uint64_t>(mask_))] = x;
        ++head_;
    }

    /// Reads the sample written `delayFrames` writes ago, interpolated by the policy.
    /// `delayFrames` is clamped to [minDelay(), maxDelay()] (see the header comment); NaN lands
    /// on minDelay(), keeping the read position valid, and is asserted against in debug builds.
    /// Output finiteness also depends on the stored samples and interpolation policy's range;
    /// sanitizing the delay does not sanitize samples or prevent every policy's arithmetic overflow.
    /// Precondition: allocate() succeeded. Real-time safe.
    [[nodiscard]] float read(double delayFrames) const noexcept
    {
        KEEL_EXPECT(capacity_ > 0);
        KEEL_EXPECT(std::isfinite(delayFrames));
        // NaN-safe clamp: NaN fails both comparisons and lands on the lower bound.
        const double low = minDelay();
        const double high = maxDelay();
        const double lo = (delayFrames > low) ? delayFrames : low;
        const double d = (lo < high) ? lo : high;
        // The read position is head - 1 - d, which must never be formed as a double. Split it
        // by flooring the *negated* delay: with offset = floor(-d) (an integer <= 0) and
        // frac = -d - offset in [0, 1), the position is exactly (head - 1 + offset) + frac.
        // Flooring -d rather than d is what puts the fraction on the correct side of the
        // integer tap: a larger delay must move the position *back*, so the integer part is
        // -ceil(d), not floor(d). An integer delay gives frac == 0 and the exact index
        // head - 1 - d, which every policy reproduces bit-exactly.
        const std::int64_t offset = fastFloor(-d);
        const float frac = static_cast<float>(-d - static_cast<double>(offset));
        // Modular unsigned arithmetic: the uint64 conversion of a negative offset is defined,
        // and 2^64 is a multiple of the power-of-two capacity, so the mask still selects the
        // right slot across the 2^64 head wrap. (Named readIndex rather than index because
        // POSIX <strings.h> declares a global index() that GCC's -Wshadow reports.)
        const std::uint64_t readIndex = head_ - std::uint64_t{1} + static_cast<std::uint64_t>(offset);
        return interp_.readWrapped(buf_.data(), mask_, static_cast<std::int64_t>(readIndex), frac);
    }

    /// Zeros the ring and restarts the head at 0. Real-time safe (bounded by the capacity).
    void clear() noexcept
    {
        std::fill(buf_.begin(), buf_.end(), 0.0f);
        head_ = 0;
    }

    /// Smallest delay whose taps are all samples the ring has already written: Interp::TapsAfter.
    [[nodiscard]] double minDelay() const noexcept { return static_cast<double>(Interp::TapsAfter); }

    /// Largest delay whose taps are all still held by the ring: capacity - 1 - Interp::TapsBefore.
    [[nodiscard]] double maxDelay() const noexcept
    {
        return static_cast<double>(capacity_ - 1 - Interp::TapsBefore);
    }

    /// Allocated ring length in frames (a power of two), 0 before a successful allocate().
    [[nodiscard]] Frames capacity() const noexcept { return capacity_; }

    /// Bytes owned by the ring buffer.
    [[nodiscard]] std::size_t footprintBytes() const noexcept { return buf_.capacity() * sizeof(float); }

    /// The policy instance, for callers that need the table behind a sinc policy.
    [[nodiscard]] const Interp& interpolator() const noexcept { return interp_; }

    /// Test seam: number of writes since allocate()/clear(), i.e. the value read() offsets from.
    [[nodiscard]] std::uint64_t headForTest() const noexcept { return head_; }

    /// Test seam: places the write cursor at an arbitrary absolute write count so the 2^32 and
    /// 2^64 wraps can be exercised without performing that many writes. The ring content is not
    /// touched, so callers normally clear() first. Never called by framework code.
    void seekHeadForTest(std::uint64_t head) noexcept { head_ = head; }

private:
    keel::base::Status allocateRing(Frames maxDelayFrames)
    {
        if (maxDelayFrames <= 0) {
            return keel::base::baseError(keel::base::BaseError::InvalidArgument,
                              "DelayLine::allocate requires maxDelayFrames > 0");
        }
        const std::int64_t needed = static_cast<std::int64_t>(maxDelayFrames) + 1 +
                                    static_cast<std::int64_t>(Interp::TapsBefore) +
                                    static_cast<std::int64_t>(Interp::TapsAfter);
        std::int64_t rounded = static_cast<std::int64_t>(kMinCapacity);
        while (rounded < needed) {
            rounded *= 2;
        }
        if (rounded > static_cast<std::int64_t>(kMaxCapacity)) {
            return keel::base::baseError(keel::base::BaseError::Capacity,
                              "DelayLine::allocate exceeds the maximum ring capacity");
        }
        buf_ = std::vector<float>(static_cast<std::size_t>(rounded), 0.0f);
        capacity_ = static_cast<Frames>(rounded);
        mask_ = static_cast<std::uint32_t>(rounded - 1);
        head_ = 0;
        return keel::base::Status::success();
    }

    std::vector<float> buf_;
    Interp interp_;
    std::uint64_t head_ = 0;
    std::uint32_t mask_ = 0;
    Frames capacity_ = 0;
};

}  // namespace keel::dsp
