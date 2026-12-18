#pragma once

#include <keel/base/platform.hpp>
#include <keel/base/roles.hpp>
#include <keel/dsp/fft.hpp>

#include <optional>
#include <vector>

// VoiceShifter's view of a real FFT (keel/spectral/voice_shifter.hpp): N windowed samples in, the
// N / 2 + 1 bins from DC to Nyquist out as interleaved (re, im) float pairs, and back. A thin
// wrapper over dsp::RealFft, promoted with the shifter from Spectral Scrambler's engine
// (products/spectralscrambler/engine/.../spectrum_fft.hpp at 5479559d), unchanged but for the names.
//
// Scaling follows dsp::RealFft: forward unscaled, inverse by 1 / N, so inverse(forward(x)) is x.
// The inverse reads only the Hermitian half; callers keep the DC and Nyquist bins real.
//
// Threads: Control (prepare), then one thread at a time (forward, inverse). prepare() allocates;
// forward() and inverse() are realtime-safe.

namespace keel::spectral::detail {

class SpectrumFft {
public:
    /// `size` is a power of two, at least 4.
    void prepare(const base::NonRealtime& nrt, int size);

    [[nodiscard]] int size() const noexcept { return size_; }
    [[nodiscard]] int bins() const noexcept { return size_ / 2 + 1; }

    /// size() samples to bins() interleaved pairs. `samples` and `spectrum` may be the same array
    /// (all input is read before any output is written); `spectrum` holds 2 * bins() floats.
    void forward(const float* samples, float* spectrum) noexcept KEEL_RT;

    /// bins() interleaved pairs to size() samples. The two arrays may be the same.
    void inverse(const float* spectrum, float* samples) noexcept KEEL_RT;

private:
    std::optional<dsp::RealFft> fft_;
    std::vector<float> time_;
    std::vector<dsp::Complex> bins_;
    int size_ = 0;
};

} // namespace keel::spectral::detail
