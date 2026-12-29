#pragma once

#include <keel/audio/view.hpp>
#include <keel/base/memory.hpp>

#include <cstdint>
#include <cstring>
#include <type_traits>
#include <utility>

// Owning planar buffer (R-BUF-03): one aligned allocation holding the channel-pointer table and
// every channel, each channel 64-byte aligned and padded to a whole cache line, zero-filled and
// pre-faulted at allocation. Sized once (NonRealtime); never resized (RS-3). Move-only.

namespace keel::audio {

template <class T>
class Buffer {
    static_assert(std::is_arithmetic_v<T> && !std::is_const_v<T>, "Buffer holds float or double samples");

public:
    static constexpr std::size_t kAlignment = KEEL_CACHE_LINE_SIZE;

    Buffer() noexcept = default;

    Buffer(const base::NonRealtime& nrt, uint32_t channels, uint32_t frames) noexcept {
        if (channels == 0) {
            return;
        }
        padded_ = static_cast<uint32_t>(base::alignUp(frames == 0 ? 1 : frames, kAlignment / sizeof(T)));
        const std::size_t tableBytes = base::alignUp(sizeof(T*) * channels, kAlignment);
        const std::size_t channelBytes = static_cast<std::size_t>(padded_) * sizeof(T);
        block_ = base::alignedAlloc(nrt, tableBytes + channelBytes * channels, kAlignment);
        if (block_ == nullptr) {
            padded_ = 0;
            return;
        }
        pointers_ = static_cast<T**>(block_);
        auto* samples = reinterpret_cast<T*>(static_cast<unsigned char*>(block_) + tableBytes);
        for (uint32_t c = 0; c < channels; ++c) {
            pointers_[c] = samples + static_cast<std::size_t>(c) * padded_;
        }
        channels_ = channels;
        frames_ = frames;
    }

    ~Buffer() noexcept { base::alignedFree(block_); }

    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;

    Buffer(Buffer&& other) noexcept
        : block_(std::exchange(other.block_, nullptr)), pointers_(std::exchange(other.pointers_, nullptr)),
          channels_(std::exchange(other.channels_, 0)), frames_(std::exchange(other.frames_, 0)),
          padded_(std::exchange(other.padded_, 0)) {}

    Buffer& operator=(Buffer&& other) noexcept {
        if (this != &other) {
            base::alignedFree(block_);
            block_ = std::exchange(other.block_, nullptr);
            pointers_ = std::exchange(other.pointers_, nullptr);
            channels_ = std::exchange(other.channels_, 0);
            frames_ = std::exchange(other.frames_, 0);
            padded_ = std::exchange(other.padded_, 0);
        }
        return *this;
    }

    [[nodiscard]] View<T> view() noexcept { return View<T>(pointers_, channels_, frames_); }
    [[nodiscard]] View<const T> view() const noexcept { return View<const T>(pointers_, channels_, frames_); }
    [[nodiscard]] View<const T> constView() const noexcept { return view(); }

    /// A view of the first `frames` frames (clamped to the capacity).
    [[nodiscard]] View<T> view(uint32_t frames) noexcept {
        return View<T>(pointers_, channels_, frames < frames_ ? frames : frames_);
    }

    /// Zeroes every channel including padding. Realtime-safe.
    void clear() noexcept {
        if (pointers_ != nullptr) {
            std::memset(pointers_[0], 0, static_cast<std::size_t>(padded_) * sizeof(T) * channels_);
        }
    }

    [[nodiscard]] uint32_t numChannels() const noexcept { return channels_; }
    [[nodiscard]] uint32_t capacity() const noexcept { return frames_; }
    [[nodiscard]] uint32_t paddedCapacity() const noexcept { return padded_; }
    [[nodiscard]] T* const* channelPointers() const noexcept { return pointers_; }
    [[nodiscard]] bool valid() const noexcept { return block_ != nullptr; }
    [[nodiscard]] std::size_t footprintBytes() const noexcept {
        return block_ == nullptr ? 0 : base::alignUp(sizeof(T*) * channels_, kAlignment) + static_cast<std::size_t>(padded_) * sizeof(T) * channels_;
    }

private:
    void* block_ = nullptr;
    T** pointers_ = nullptr;
    uint32_t channels_ = 0;
    uint32_t frames_ = 0;
    uint32_t padded_ = 0;
};

} // namespace keel::audio
