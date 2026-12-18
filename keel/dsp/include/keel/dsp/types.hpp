#pragma once

#include <cstddef>
#include <cstdint>

// Frame and channel arithmetic types used by the DSP units. Frame counts inside dsp are signed so
// that positions can be negative and floor arithmetic stays exact (absolute-position timing,
// docs/REALTIME_SAFETY.md RS-12b); the audio module's views use unsigned counts at the block edge.

namespace keel::dsp {

/// Absolute frame position counted from prepare()/reset(). Never wraps in practice.
using SampleIndex = std::int64_t;

/// Block-local frame counts and offsets.
using Frames = std::int32_t;

/// Channel counts and indices.
using ChannelCount = std::int32_t;

/// Alignment, in bytes, of every framework-owned audio allocation.
inline constexpr std::size_t kBufferAlignment = 64;

[[nodiscard]] constexpr bool isPowerOfTwo(std::int64_t value) noexcept {
    return value > 0 && (value & (value - 1)) == 0;
}

[[nodiscard]] constexpr bool isPowerOfTwo(std::uint64_t value) noexcept {
    return value != 0 && (value & (value - 1)) == 0;
}

[[nodiscard]] constexpr bool isPowerOfTwo(std::uint32_t value) noexcept {
    return isPowerOfTwo(static_cast<std::uint64_t>(value));
}

[[nodiscard]] constexpr bool isPowerOfTwo(std::int32_t value) noexcept {
    return isPowerOfTwo(static_cast<std::int64_t>(value));
}

} // namespace keel::dsp
