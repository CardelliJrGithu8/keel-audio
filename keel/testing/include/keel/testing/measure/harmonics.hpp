#pragma once

#include <keel/testing/measure/fft.hpp>

#include <cmath>
#include <cstddef>
#include <span>
#include <vector>

// Coherent harmonic and alias measurement (the DSP roadmap's E1; docs/TESTING.md "Measurement kit"). The tone is
// rendered so that a whole number of its periods fills the analysis - it sits on bin `bin` of an N-point transform -
// so no window is needed and every harmonic below the fold lands on a bin of its own. On an odd bin of a
// power-of-two N, an aliased harmonic cannot land on a true one (the DSP library's DL-007, lab/dl007/alias_table.py),
// so whatever is off the harmonic bins is alias or noise. Keel's own oscillator test measures the polyBLEP saw this
// way (keel/dsp/tests/oscillator_test.cpp); the kit's numbers must be that test's numbers.

namespace keel::testing::measure {

/// The frequency of bin `bin` of an `n`-point transform at `sampleRate`.
[[nodiscard]] constexpr double binFrequency(double sampleRate, std::size_t n, std::size_t bin) noexcept {
    return n == 0 ? 0.0 : sampleRate * static_cast<double>(bin) / static_cast<double>(n);
}

/// The odd bin of an `n`-point transform nearest `hz` at `sampleRate`, at least 1 and below n / 2.
[[nodiscard]] inline std::size_t oddBinNear(double sampleRate, std::size_t n, double hz) noexcept {
    if (n < 4 || !(sampleRate > 0.0) || !(hz > 0.0)) {
        return std::size_t{1};
    }
    const double exact = hz * static_cast<double>(n) / sampleRate;
    auto bin = static_cast<std::size_t>(std::llround(exact));
    if (bin % 2 == 0) {
        if (exact >= static_cast<double>(bin)) {
            bin += 1;
        } else {
            bin = bin > 1 ? bin - 1 : std::size_t{1};
        }
    }
    const std::size_t top = n / 2 - 1;
    if (bin > top) {
        bin = top % 2 == 1 ? top : top - 1;
    }
    return bin;
}

/// What one coherent render holds, relative to its fundamental. Levels are power ratios in decibels.
struct HarmonicReport {
    bool valid = false;                ///< a power-of-two render, a bin below the fold, a fundamental with energy
    std::size_t bins = 0;              ///< N
    std::size_t harmonicsBelowFold = 0; ///< harmonics 1 .. h with h * bin <= N / 2
    double fundamentalDb = -300.0;     ///< the fundamental's level, dB relative to a full-scale sine
    double harmonicsDb = -300.0;       ///< every harmonic from the 2nd up, below the fold (THD)
    double inharmonicDb = -300.0;      ///< everything off the harmonic bins, DC aside: alias and noise (DL-007's alias)
    double worstInharmonicDb = -300.0; ///< the loudest single bin off the harmonics (the oscillator test's worst alias)
    double worstInharmonicHz = 0.0;    ///< and its frequency
};

/// Measures a coherent render: `samples` is N (a power of two) samples whose fundamental sits on bin `bin`
/// (0 < bin < N / 2). An even `bin` is measured too, but an aliased harmonic can then land on a true one and count
/// as a harmonic. Invalid (all levels at the floor) when N or the bin is not usable or the fundamental is silent.
[[nodiscard]] inline HarmonicReport harmonics(std::span<const float> samples, std::size_t bin, double sampleRate) {
    HarmonicReport report;
    const std::size_t n = samples.size();
    report.bins = n;
    if (!isFftSize(n) || bin == 0 || bin >= n / 2) {
        return report;
    }
    const std::vector<double> power = powerSpectrum(samples, n);
    const std::size_t nyquist = n / 2;
    // One-sided, every bin but DC and Nyquist stands for two of the full spectrum.
    const auto twoSided = [&](std::size_t k) { return k == 0 || k == nyquist ? power[k] : 2.0 * power[k]; };
    const double fundamental = twoSided(bin);
    if (!(fundamental > 0.0)) {
        return report;
    }
    double harmonicPower = 0.0;
    double inharmonicPower = 0.0;
    double worst = 0.0;
    std::size_t worstBin = 0;
    for (std::size_t k = 1; k <= nyquist; ++k) {
        if (k % bin == 0) {
            harmonicPower += k == bin ? 0.0 : twoSided(k);
            report.harmonicsBelowFold += 1;
            continue;
        }
        inharmonicPower += twoSided(k);
        if (power[k] > worst) {
            worst = power[k];
            worstBin = k;
        }
    }
    report.valid = true;
    // A full-scale sine on a bin has |X| = N / 2 there, so 2 |X|^2 = N^2 / 2 is 0 dB.
    report.fundamentalDb = powerRatioDb(fundamental, static_cast<double>(n) * static_cast<double>(n) / 2.0);
    report.harmonicsDb = powerRatioDb(harmonicPower, fundamental);
    report.inharmonicDb = powerRatioDb(inharmonicPower, fundamental);
    report.worstInharmonicDb = powerRatioDb(worst, power[bin]);
    report.worstInharmonicHz = binFrequency(sampleRate, n, worstBin);
    return report;
}

/// The level of bin `bin` of a coherent render, dB relative to a full-scale sine: a gain measured at one frequency
/// is the output's level there minus the input's.
[[nodiscard]] inline double coherentLevelDb(std::span<const float> samples, std::size_t bin) {
    const std::size_t n = samples.size();
    if (!isFftSize(n) || bin == 0 || bin >= n / 2) {
        return -300.0;
    }
    const std::vector<double> power = powerSpectrum(samples, n);
    return powerRatioDb(2.0 * power[bin], static_cast<double>(n) * static_cast<double>(n) / 2.0);
}

} // namespace keel::testing::measure
