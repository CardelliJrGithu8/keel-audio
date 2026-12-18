#pragma once

#include <keel/base/assert.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <type_traits>

// Non-owning planar audio view (R-BUF-01, R-BUF-02). A view is a channel-pointer table plus a
// channel count, a frame count and a frame offset applied to every channel, so slicing frames
// and selecting a contiguous channel range never allocates. Views over host memory are zero-copy.
// Threads: any; trivially copyable; no allocation.

namespace keel::audio {

template <class T>
class View {
public:
    using Sample = T;
    using MutableSample = std::remove_const_t<T>;

    constexpr View() noexcept = default;

    constexpr View(T* const* channelPointers, uint32_t numChannels, uint32_t numFrames, uint32_t frameOffset = 0) noexcept
        : channels_(channelPointers), numChannels_(numChannels), numFrames_(numFrames), offset_(frameOffset) {}

    /// Mutable views convert to read-only views implicitly.
    template <class U>
        requires(std::is_same_v<T, const U>)
    constexpr View(const View<U>& other) noexcept // NOLINT(google-explicit-constructor)
        : channels_(other.channelPointers()), numChannels_(other.numChannels()), numFrames_(other.numFrames()),
          offset_(other.frameOffset()) {}

    [[nodiscard]] constexpr uint32_t numChannels() const noexcept { return numChannels_; }
    [[nodiscard]] constexpr uint32_t numFrames() const noexcept { return numFrames_; }
    [[nodiscard]] constexpr uint32_t frameOffset() const noexcept { return offset_; }
    [[nodiscard]] constexpr bool empty() const noexcept { return numChannels_ == 0 || numFrames_ == 0; }
    [[nodiscard]] constexpr T* const* channelPointers() const noexcept { return channels_; }

    /// Pointer to frame 0 of a channel (offset applied).
    [[nodiscard]] constexpr T* data(uint32_t channel) const noexcept {
        KEEL_EXPECT(channel < numChannels_);
        return channels_[channel] + offset_;
    }

    [[nodiscard]] constexpr std::span<T> channel(uint32_t index) const noexcept {
        return std::span<T>(data(index), numFrames_);
    }

    [[nodiscard]] constexpr T& at(uint32_t channel, uint32_t frame) const noexcept {
        KEEL_EXPECT(frame < numFrames_);
        return data(channel)[frame];
    }

    /// Frames [start, start + count) of every channel.
    [[nodiscard]] constexpr View slice(uint32_t start, uint32_t count) const noexcept {
        KEEL_EXPECT(start + count <= numFrames_);
        return View(channels_, numChannels_, count, offset_ + start);
    }

    /// Channels [first, first + count) with the same frames.
    [[nodiscard]] constexpr View channels(uint32_t first, uint32_t count) const noexcept {
        KEEL_EXPECT(first + count <= numChannels_);
        return View(channels_ + first, count, numFrames_, offset_);
    }

    /// True when every channel's frame 0 is aligned to `alignment` bytes.
    [[nodiscard]] bool isAligned(std::size_t alignment) const noexcept {
        for (uint32_t c = 0; c < numChannels_; ++c) {
            if ((reinterpret_cast<std::uintptr_t>(data(c)) & (alignment - 1)) != 0) {
                return false;
            }
        }
        return true;
    }

    /// True when any channel of this view shares memory with any channel of `other`.
    [[nodiscard]] bool aliases(const View<const MutableSample>& other) const noexcept {
        for (uint32_t a = 0; a < numChannels_; ++a) {
            const MutableSample* thisBegin = data(a);
            const MutableSample* thisEnd = thisBegin + numFrames_;
            for (uint32_t b = 0; b < other.numChannels(); ++b) {
                const MutableSample* otherBegin = other.data(b);
                const MutableSample* otherEnd = otherBegin + other.numFrames();
                if (thisBegin < otherEnd && otherBegin < thisEnd) {
                    return true;
                }
            }
        }
        return false;
    }

private:
    T* const* channels_ = nullptr;
    uint32_t numChannels_ = 0;
    uint32_t numFrames_ = 0;
    uint32_t offset_ = 0;
};

template <class T>
using ConstView = View<const T>;

} // namespace keel::audio
