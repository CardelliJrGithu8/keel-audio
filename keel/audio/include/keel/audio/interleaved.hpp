#pragma once

#include <keel/base/assert.hpp>

#include <cstddef>
#include <cstdint>

// Interleaved sample view used only at device and file edges (ADR-0005). Frame f, channel c is
// data[f * channels + c].

namespace keel::audio {

template <class T>
struct Interleaved {
    T* data = nullptr;
    uint32_t channels = 0;
    uint32_t frames = 0;

    constexpr Interleaved() noexcept = default;
    constexpr Interleaved(T* samples, uint32_t numChannels, uint32_t numFrames) noexcept
        : data(samples), channels(numChannels), frames(numFrames) {}

    [[nodiscard]] constexpr T* frame(uint32_t index) const noexcept {
        KEEL_EXPECT(index < frames);
        return data + static_cast<std::size_t>(index) * channels;
    }
    [[nodiscard]] constexpr T& at(uint32_t frameIndex, uint32_t channel) const noexcept {
        KEEL_EXPECT(channel < channels);
        return frame(frameIndex)[channel];
    }
    [[nodiscard]] constexpr bool empty() const noexcept { return channels == 0 || frames == 0; }
};

} // namespace keel::audio
