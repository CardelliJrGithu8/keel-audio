#pragma once

#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/dsp/fft.hpp>

#include <cstdint>
#include <span>
#include <vector>

// Sinusoidal resynthesis (docs/SPECTRAL.md §5): peaks picked from a frame's bins with parabolic
// interpolation, and an oscillator bank that renders the hop between frames with partials
// matched frame to frame by frequency, fading unmatched ones out and new ones in.
//
// Frequencies are in bins (bin 1 = sampleRate / fftSize); magnitudes are the transform's (see
// spectral::sineBinMagnitude for the scale of a sine). configure allocates; the rest is
// realtime-safe.

namespace keel::spectral {

struct Peak {
    float frequency = 0.0f; ///< bins, fractional
    float magnitude = 0.0f; ///< interpolated bin magnitude
    float phase = 0.0f;     ///< turns, at the peak bin
};

/// Local maxima above `threshold` (magnitude), strongest first, at most out.size(). Returns the count.
std::uint32_t pickPeaks(std::span<const dsp::Complex> bins, float threshold, std::span<Peak> out) noexcept;

class OscillatorBank {
public:
    [[nodiscard]] base::Status configure(const base::NonRealtime& nrt, std::uint32_t maxPartials, std::uint32_t fftSize,
                                         std::uint32_t hop);
    void reset() noexcept;

    [[nodiscard]] std::uint32_t maxPartials() const noexcept { return static_cast<std::uint32_t>(partials_.size()); }
    [[nodiscard]] std::uint32_t activePartials() const noexcept;

    /// The peaks of the next frame become the targets reached after `hop` samples: each peak
    /// continues the running partial nearest in frequency (within one bin), others start silent
    /// at the peak's phase; running partials without a peak fade out. `amplitudeScale` turns a
    /// magnitude into a rendered amplitude (2 / windowSum for a sine at full scale).
    void setTargets(std::span<const Peak> peaks, float amplitudeScale) noexcept;
    /// Adds `frames` samples (the hop, or less at a block edge) to `out`.
    void render(float* out, std::uint32_t frames) noexcept;

private:
    struct Partial {
        float frequency = 0.0f; ///< turns per sample
        float amplitude = 0.0f;
        float phase = 0.0f; ///< turns
        float frequencyStep = 0.0f;
        float amplitudeStep = 0.0f;
        std::uint32_t remaining = 0; ///< samples until the targets are reached
        bool active = false;
        bool matched = false;
    };

    std::vector<Partial> partials_;
    std::uint32_t fftSize_ = 0;
    std::uint32_t hop_ = 0;
};

} // namespace keel::spectral
