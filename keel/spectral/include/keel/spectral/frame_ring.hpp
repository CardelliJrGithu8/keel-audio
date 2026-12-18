#pragma once

#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>

#include <cstdint>
#include <vector>

// The streaming state of one channel of a frame-based process (docs/SPECTRAL.md §1): an input
// ring that hands out the last `frameSize` samples whenever `hop` new ones arrived, and an
// output accumulator that overlap-adds the synthesis frames and releases a sample only once every
// frame containing it has been added.
//
// Timing. Frames are due at push counts that are multiples of `hop`; the frame due at push count
// t covers input samples [t - frameSize, t). Output sample n is complete after the frame at the
// largest multiple of hop that is at most n + frameSize, which arrives with input sample
// n + frameSize - 1 at the latest. The ring therefore releases output sample n as the sample at
// host position n + frameSize - 1: the latency is frameSize - 1 regardless of how the host cuts
// the stream into blocks, so the output is identical under every block partition (the same
// guarantee docs/MODULATION.md §1 gives voices). A host that always delivers hop-aligned blocks
// could get away with frameSize - hop; the fixed figure is the price of partition independence.
//
// Sequence per block: push until a frame is due or the input ends; pull what is available; when
// a frame is due, readFrame, process, writeFrame, then pull again. A due frame withholds the one
// output sample that depends on it. configure allocates; everything else is realtime-safe.

namespace keel::spectral {

class FrameRing {
public:
    /// frameSize a power of two at least 4, hop a divisor of frameSize.
    [[nodiscard]] base::Status configure(const base::NonRealtime& nrt, std::uint32_t frameSize, std::uint32_t hop);
    void reset() noexcept KEEL_RT;

    [[nodiscard]] std::uint32_t frameSize() const noexcept KEEL_RT { return size_; }
    [[nodiscard]] std::uint32_t hop() const noexcept KEEL_RT { return hop_; }
    [[nodiscard]] std::uint32_t latency() const noexcept KEEL_RT { return size_ == 0 ? 0 : size_ - 1; }
    [[nodiscard]] std::uint64_t pushed() const noexcept KEEL_RT { return pushed_; }

    /// Pushes input until a frame becomes due or the input ends; returns the count consumed.
    std::uint32_t push(const float* in, std::uint32_t count) noexcept KEEL_RT;
    [[nodiscard]] bool frameDue() const noexcept KEEL_RT { return frameDue_; }
    /// The last frameSize samples pushed, oldest first (zeros before the stream started).
    void readFrame(float* out) const noexcept KEEL_RT;
    /// Overlap-adds the synthesis frame of the due analysis frame and clears the due flag.
    void writeFrame(const float* frame) noexcept KEEL_RT;
    /// Output samples that may be pulled now.
    [[nodiscard]] std::uint32_t available() const noexcept KEEL_RT;
    /// Pulls up to `count` output samples (at most available()); returns the number written.
    std::uint32_t pull(float* out, std::uint32_t count) noexcept KEEL_RT;

private:
    std::uint32_t size_ = 0;
    std::uint32_t hop_ = 0;
    std::uint64_t pushed_ = 0;  ///< input samples pushed (the push count)
    std::uint64_t emitted_ = 0; ///< host positions emitted
    std::uint32_t sinceFrame_ = 0;
    bool frameDue_ = false;
    std::vector<float> in_;  ///< ring: sample i at i mod size
    std::vector<float> acc_; ///< ring: output sample n at n mod size
};

} // namespace keel::spectral
