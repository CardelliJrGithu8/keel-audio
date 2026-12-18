#pragma once

#include <cstdint>
#include <span>

// Analysis and synthesis windows for frame-based processing (docs/SPECTRAL.md §2). These are the
// exact periodic windows of a frame length, computed once at configuration time; grain
// envelopes use dsp::WindowTable instead.

namespace keel::spectral {

enum class WindowShape : std::uint8_t {
    Rectangular,
    Hann,
    Hamming,
    Blackman,
    BlackmanHarris,
    Sine, ///< sqrt of the periodic Hann: analysis and synthesis pairs of it sum to a constant
};

inline constexpr std::uint32_t kWindowShapeCount = 6;

[[nodiscard]] const char* windowShapeName(WindowShape shape) noexcept;

/// Fills `out` with the periodic window of its length: out[n] = w(n / N). Not realtime (libm).
void fillWindow(WindowShape shape, std::span<float> out) noexcept;

} // namespace keel::spectral
