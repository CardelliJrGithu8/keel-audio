#pragma once

#include <bit>
#include <cmath>
#include <complex>
#include <cstddef>
#include <numbers>
#include <span>
#include <utility>
#include <vector>

// The measurement kit's FFT (the DSP roadmap's E1, docs/TESTING.md "Measurement kit"). Double precision and
// self-contained on purpose: a measurement must not share code with what it measures - the DSP library's OR-001
// found that a reference sharing the unit's own code makes a gate true by construction - and keel::dsp's FFT is
// itself something products are measured through. Test and analysis code only: it allocates.

namespace keel::testing::measure {

/// Whether `n` is a power of two of at least 2, the sizes fft() takes.
[[nodiscard]] constexpr bool isFftSize(std::size_t n) noexcept { return n >= 2 && std::has_single_bit(n); }

/// The smallest FFT size at or above `n`.
[[nodiscard]] constexpr std::size_t fftSizeAtLeast(std::size_t n) noexcept { return n <= 2 ? 2 : std::bit_ceil(n); }

/// The forward DFT of `data` in place, unscaled: X[k] = sum x[n] e^(-2 pi i k n / N). Iterative radix-2, the
/// twiddles computed per stage from the exact angle rather than by recurrence, so a 2^16-point transform keeps
/// about 1e-15 of relative accuracy. Returns false, leaving `data` alone, when its size is not a power of two.
inline bool fft(std::span<std::complex<double>> data) {
    const std::size_t n = data.size();
    if (!isFftSize(n)) {
        return false;
    }
    for (std::size_t i = 1, j = 0; i < n; ++i) { // bit-reversal permutation
        std::size_t bit = n >> 1;
        for (; (j & bit) != 0; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            std::swap(data[i], data[j]);
        }
    }
    for (std::size_t length = 2; length <= n; length <<= 1) {
        const std::size_t half = length / 2;
        const double step = -2.0 * std::numbers::pi / static_cast<double>(length);
        for (std::size_t k = 0; k < half; ++k) {
            const double angle = step * static_cast<double>(k);
            const std::complex<double> twiddle(std::cos(angle), std::sin(angle));
            for (std::size_t start = 0; start < n; start += length) {
                const std::complex<double> odd = twiddle * data[start + k + half];
                data[start + k + half] = data[start + k] - odd;
                data[start + k] += odd;
            }
        }
    }
    return true;
}

/// The one-sided spectrum of `samples` times `window` (empty: rectangular), zero-padded to `size` (a power of two at
/// least as long as the samples): X[k] for k = 0 .. size/2. Empty when `size` is not usable or the window's length
/// differs from the samples'.
[[nodiscard]] inline std::vector<std::complex<double>> spectrum(std::span<const float> samples, std::size_t size,
                                                                std::span<const double> window = {}) {
    if (!isFftSize(size) || samples.size() > size || (!window.empty() && window.size() != samples.size())) {
        return {};
    }
    std::vector<std::complex<double>> bins(size);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const double w = window.empty() ? 1.0 : window[i];
        bins[i] = std::complex<double>(w * static_cast<double>(samples[i]), 0.0);
    }
    static_cast<void>(fft(bins));
    bins.resize(size / 2 + 1);
    return bins;
}

/// The one-sided power spectrum: |X[k]|^2 of spectrum() for k = 0 .. size/2, empty where spectrum() is.
[[nodiscard]] inline std::vector<double> powerSpectrum(std::span<const float> samples, std::size_t size,
                                                       std::span<const double> window = {}) {
    const std::vector<std::complex<double>> bins = spectrum(samples, size, window);
    std::vector<double> power(bins.size());
    for (std::size_t k = 0; k < power.size(); ++k) {
        power[k] = std::norm(bins[k]);
    }
    return power;
}

/// A power ratio in decibels; `floorDb` for a ratio that is not positive, so silence compares as a number.
[[nodiscard]] inline double powerRatioDb(double numerator, double denominator, double floorDb = -300.0) noexcept {
    if (!(numerator > 0.0) || !(denominator > 0.0)) {
        return floorDb;
    }
    const double db = 10.0 * std::log10(numerator / denominator);
    return db < floorDb ? floorDb : db;
}

} // namespace keel::testing::measure
