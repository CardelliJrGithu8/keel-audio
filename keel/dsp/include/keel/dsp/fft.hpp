#pragma once

#include <keel/base/platform.hpp>
#include <keel/base/roles.hpp>

#include <cstdint>
#include <span>
#include <vector>

// Fast Fourier transform (docs/ARCHITECTURE.md §4 `dsp`, docs/DSP_DESIGN.md §5): an in-house
// complex transform (decimation in time over bit-reversed data, two radix-2 stages fused per pass,
// vector butterflies through the per-target kernels of detail/fft_kernels.hpp) and a real-input
// transform that runs a half-size complex transform over (even, odd) sample pairs and splits the
// result into the Hermitian half.
//
// Conventions: forward uses e^{-2 pi i k n / N} without scaling; inverse scales by 1 / N, so
// inverse(forward(x)) == x up to rounding. Sizes are powers of two: at least 2 for the complex
// transform and at least 4 for the real one.
//
// Construction allocates (NonRealtime). forward() and inverse() are realtime-safe: no allocation,
// no libm. A plan is immutable after construction, so one Fft may serve any number of threads at
// once; RealFft owns scratch and belongs to one thread at a time.

namespace keel::dsp {

struct Complex {
    float re = 0.0f;
    float im = 0.0f;

    [[nodiscard]] constexpr float magnitudeSquared() const noexcept { return re * re + im * im; }
};

class Fft {
public:
    /// Precondition: size is a power of two and at least 2 (asserted; otherwise the transform is a no-op).
    Fft(const base::NonRealtime& nrt, std::uint32_t size);

    [[nodiscard]] std::uint32_t size() const noexcept { return size_; }
    [[nodiscard]] bool valid() const noexcept { return size_ >= 2; }

    /// out[k] = sum_n in[n] e^{-2 pi i k n / N}. `in` and `out` may be the same span.
    void forward(std::span<const Complex> in, std::span<Complex> out) const noexcept KEEL_RT;
    /// out[n] = (1 / N) sum_k in[k] e^{+2 pi i k n / N}. `in` and `out` may be the same span.
    void inverse(std::span<const Complex> in, std::span<Complex> out) const noexcept KEEL_RT;

private:
    struct Pass {
        std::uint32_t length; ///< the shorter stage length in complex values (a fused pass covers length and 2 * length)
        std::uint32_t twiddleOffset; ///< into twiddles_
        bool fused;
    };

    void transform(Complex* data, bool inverse) const noexcept KEEL_RT;

    std::uint32_t size_ = 0;
    std::vector<std::uint32_t> swaps_; ///< bit-reversal pairs (i, j) with i < j, flattened
    std::vector<float> twiddles_;      ///< per pass, laid out as detail/fft_kernels.hpp describes
    std::vector<Pass> passes_;         ///< after the first pass (lengths 2 and 4), in order
};

/// Real-input transform of N samples to N / 2 + 1 bins (DC to Nyquist), and back.
class RealFft {
public:
    /// Precondition: size is a power of two and at least 4.
    RealFft(const base::NonRealtime& nrt, std::uint32_t size);

    [[nodiscard]] std::uint32_t size() const noexcept { return size_; }
    [[nodiscard]] std::uint32_t bins() const noexcept { return size_ / 2 + 1; }
    [[nodiscard]] bool valid() const noexcept { return size_ >= 4; }

    /// `in` holds size() samples, `out` bins() complex values.
    void forward(std::span<const float> in, std::span<Complex> out) noexcept KEEL_RT;
    /// `in` holds bins() complex values (the Hermitian half), `out` size() samples.
    void inverse(std::span<const Complex> in, std::span<float> out) noexcept KEEL_RT;

private:
    std::uint32_t size_ = 0;
    Fft half_;                         ///< the size / 2 complex transform of (even, odd) pairs
    std::vector<Complex> scratch_;     ///< size / 2 complex values
    std::vector<float> splitTwiddles_; ///< (cos, sin)(2 pi k / size) for k <= size / 2
};

/// 20 log10 of a magnitude, with a floor at -200 dB for zero.
[[nodiscard]] float magnitudeToDecibels(float magnitude) noexcept;

} // namespace keel::dsp
