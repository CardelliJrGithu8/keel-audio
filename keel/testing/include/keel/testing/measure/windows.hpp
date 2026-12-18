#pragma once

#include <cmath>
#include <cstddef>
#include <numbers>
#include <vector>

// Analysis windows for the measurement kit (docs/TESTING.md "Measurement kit"). Symmetric - the end points sit on
// the window's zeros or feet - as band_level.hpp's Hann and the DSP library's numpy oracles are, so a number the
// kit gives and a number the oracle gives are the same number.

namespace keel::testing::measure {

/// The symmetric Hann window of `length` samples: 0.5 - 0.5 cos(2 pi n / (length - 1)).
[[nodiscard]] inline std::vector<double> hannWindow(std::size_t length) {
    std::vector<double> w(length, 1.0);
    if (length < 2) {
        return w;
    }
    const double scale = 2.0 * std::numbers::pi / static_cast<double>(length - 1);
    for (std::size_t n = 0; n < length; ++n) {
        w[n] = 0.5 - 0.5 * std::cos(scale * static_cast<double>(n));
    }
    return w;
}

/// The symmetric four-term Blackman-Harris window (sidelobes near -92 dB), as the DSP library's OR-001 sideband
/// meter (lab/or001/or001_detect.py, blackman_harris) uses it.
[[nodiscard]] inline std::vector<double> blackmanHarrisWindow(std::size_t length) {
    std::vector<double> w(length, 1.0);
    if (length < 2) {
        return w;
    }
    constexpr double a0 = 0.35875;
    constexpr double a1 = 0.48829;
    constexpr double a2 = 0.14128;
    constexpr double a3 = 0.01168;
    const double scale = 2.0 * std::numbers::pi / static_cast<double>(length - 1);
    for (std::size_t n = 0; n < length; ++n) {
        const double x = scale * static_cast<double>(n);
        w[n] = a0 - a1 * std::cos(x) + a2 * std::cos(2.0 * x) - a3 * std::cos(3.0 * x);
    }
    return w;
}

} // namespace keel::testing::measure
