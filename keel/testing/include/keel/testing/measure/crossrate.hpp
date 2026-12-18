#pragma once

#include <keel/testing/measure/fft.hpp>
#include <keel/testing/measure/windows.hpp>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <limits>
#include <numbers>
#include <span>
#include <vector>

// The cross-rate mode (the DSP roadmap's E1; docs/TESTING.md "Measurement kit"): the same input rendered at 44.1,
// 48, 96 and 192 kHz, each render resampled to one rate, and the third-octave levels compared. A constant fixed in
// samples where it was meant in time - a declick of 128 samples, a filter coefficient computed once for 48 kHz -
// changes the sound with the host's rate, and only a comparison across rates sees it, since every render on its own
// is self-consistent (the C4 redesign note: static defects need a reference, the null or this). Resampling is by the
// DFT - the spectrum cut or zero-padded to the new length - so it is exact for a render periodic over its length and
// band-limited by construction; a render that is not periodic wraps at its ends, so the levels come from the middle.

namespace keel::testing::measure {

/// The DFT of any length: Bluestein's chirp-z transform through fft(). Forward and unscaled, as fft() is.
[[nodiscard]] inline std::vector<std::complex<double>> dft(std::span<const std::complex<double>> input) {
    const std::size_t n = input.size();
    if (n == 0) {
        return {};
    }
    if (isFftSize(n)) {
        std::vector<std::complex<double>> out(input.begin(), input.end());
        static_cast<void>(fft(out));
        return out;
    }
    // w[k] = exp(-i pi k^2 / n); X[k] = conj(w[k]) * sum x[j] w[j] conj(w[k - j]) ... written as a convolution.
    std::vector<std::complex<double>> chirp(n);
    for (std::size_t k = 0; k < n; ++k) {
        // k^2 mod 2n keeps the angle small, so the chirp stays accurate for a long transform.
        const auto k2 = static_cast<double>((static_cast<unsigned long long>(k) * k) % (2ull * n));
        const double angle = -std::numbers::pi * k2 / static_cast<double>(n);
        chirp[k] = std::complex<double>(std::cos(angle), std::sin(angle));
    }
    const std::size_t m = fftSizeAtLeast(2 * n - 1);
    std::vector<std::complex<double>> a(m);
    std::vector<std::complex<double>> b(m);
    for (std::size_t k = 0; k < n; ++k) {
        a[k] = input[k] * chirp[k];
        b[k] = std::conj(chirp[k]);
        if (k != 0) {
            b[m - k] = std::conj(chirp[k]);
        }
    }
    static_cast<void>(fft(a));
    static_cast<void>(fft(b));
    for (std::size_t k = 0; k < m; ++k) {
        a[k] *= b[k];
    }
    // The inverse through the forward transform: conj(fft(conj(x))) / m.
    for (std::complex<double>& v : a) {
        v = std::conj(v);
    }
    static_cast<void>(fft(a));
    std::vector<std::complex<double>> out(n);
    for (std::size_t k = 0; k < n; ++k) {
        out[k] = std::conj(a[k]) / static_cast<double>(m) * chirp[k];
    }
    return out;
}

/// The inverse of dft(), scaled by 1 / n.
[[nodiscard]] inline std::vector<std::complex<double>> inverseDft(std::span<const std::complex<double>> input) {
    std::vector<std::complex<double>> conjugated(input.size());
    for (std::size_t k = 0; k < input.size(); ++k) {
        conjugated[k] = std::conj(input[k]);
    }
    std::vector<std::complex<double>> out = dft(conjugated);
    for (std::complex<double>& v : out) {
        v = std::conj(v) / static_cast<double>(input.size());
    }
    return out;
}

/// `samples` at `fromRate` resampled to `toRate` by the DFT: the length becomes round(length * toRate / fromRate),
/// and the spectrum is cut above the lower Nyquist (or zero-padded), its Nyquist bin split when it is kept.
[[nodiscard]] inline std::vector<double> resampleByDft(std::span<const float> samples, double fromRate, double toRate) {
    const std::size_t n = samples.size();
    if (n == 0 || !(fromRate > 0.0) || !(toRate > 0.0)) {
        return {};
    }
    const auto m = static_cast<std::size_t>(std::llround(static_cast<double>(n) * toRate / fromRate));
    if (m == 0) {
        return {};
    }
    std::vector<std::complex<double>> in(n);
    for (std::size_t i = 0; i < n; ++i) {
        in[i] = std::complex<double>(static_cast<double>(samples[i]), 0.0);
    }
    const std::vector<std::complex<double>> spectrum = dft(in);
    std::vector<std::complex<double>> moved(m);
    const std::size_t keep = std::min(n, m) / 2; // positive frequencies kept, Nyquist excluded
    moved[0] = spectrum[0];
    for (std::size_t k = 1; k < keep + (std::min(n, m) % 2); ++k) {
        moved[k] = spectrum[k];
        moved[m - k] = spectrum[n - k];
    }
    if (std::min(n, m) % 2 == 0 && keep > 0) {
        // The shorter length's Nyquist bin: half of it at each end, so a real signal stays real.
        const std::complex<double> nyquist = n <= m ? spectrum[keep] : 0.5 * (spectrum[keep] + spectrum[n - keep]);
        moved[keep] += 0.5 * nyquist;
        moved[m - keep] += 0.5 * nyquist;
    }
    const std::vector<std::complex<double>> back = inverseDft(moved);
    std::vector<double> out(m);
    const double scale = static_cast<double>(m) / static_cast<double>(n);
    for (std::size_t i = 0; i < m; ++i) {
        out[i] = back[i].real() * scale;
    }
    return out;
}

/// The centre frequencies of the base-2 third-octave bands, 1000 * 2^(k / 3), from `lowHz` to `highHz`.
[[nodiscard]] inline std::vector<double> thirdOctaveCentres(double lowHz = 25.0, double highHz = 16000.0) {
    std::vector<double> centres;
    for (int k = -30; k <= 30; ++k) {
        const double centre = 1000.0 * std::pow(2.0, static_cast<double>(k) / 3.0);
        if (centre >= lowHz * 0.999 && centre <= highHz * 1.001) {
            centres.push_back(centre);
        }
    }
    return centres;
}

/// The level in each third-octave band of `samples` at `rate`, dB relative to a full-scale sine, from a
/// Hann-windowed power spectrum of the middle `length` samples (a power of two; the render's whole length when 0).
/// A band with no bin in it reads -300 dB.
[[nodiscard]] inline std::vector<double> thirdOctaveLevelsDb(std::span<const double> samples, double rate,
                                                             std::span<const double> centres,
                                                             std::size_t length = 0) {
    std::vector<double> levels(centres.size(), -300.0);
    std::size_t n = length == 0 ? samples.size() : length;
    while (n > 1 && !isFftSize(n)) {
        n &= n - 1; // the largest power of two below
    }
    if (n < 64 || n > samples.size() || !(rate > 0.0)) {
        return levels;
    }
    const std::size_t start = (samples.size() - n) / 2;
    std::vector<float> middle(n);
    for (std::size_t i = 0; i < n; ++i) {
        middle[i] = static_cast<float>(samples[start + i]);
    }
    const std::vector<double> window = hannWindow(n);
    double windowPower = 0.0;
    for (const double w : window) {
        windowPower += w * w;
    }
    const std::vector<double> power = powerSpectrum(middle, n, window);
    const double binHz = rate / static_cast<double>(n);
    const double edge = std::pow(2.0, 1.0 / 6.0);
    for (std::size_t b = 0; b < centres.size(); ++b) {
        double sum = 0.0;
        bool any = false;
        for (std::size_t k = 1; k < power.size(); ++k) {
            const double f = binHz * static_cast<double>(k);
            if (f >= centres[b] / edge && f < centres[b] * edge) {
                sum += k == power.size() - 1 ? power[k] : 2.0 * power[k];
                any = true;
            }
        }
        // Mean square of the band-limited signal, as band_level.hpp reports it, plus 3 dB so a full-scale sine reads 0.
        const double meanSquare = sum / (static_cast<double>(n) * windowPower);
        levels[b] = any ? powerRatioDb(meanSquare, 0.5) : -300.0;
    }
    return levels;
}

/// What the cross-rate comparison found: per rate, the largest third-octave difference from the reference render.
struct CrossRateReport {
    std::vector<double> rates;
    std::vector<double> worstDifferenceDb; ///< per rate, max over the bands of |level - reference level|
    std::vector<double> worstBandHz;       ///< and the band where it is
    double worstDb = 0.0;                  ///< the largest of them
};

/// Compares renders of the same input at several rates, each resampled to `commonRate`, by their third-octave levels
/// between `lowHz` and `highHz`, against the render at `referenceIndex`. A band quieter than `floorDb` in both
/// renders is not compared: noise floors differ between rates and say nothing about the unit.
[[nodiscard]] inline CrossRateReport crossRate(std::span<const std::vector<float>> renders, std::span<const double> rates,
                                               std::size_t referenceIndex, double commonRate = 48000.0,
                                               double lowHz = 25.0, double highHz = 16000.0, double floorDb = -90.0) {
    CrossRateReport report;
    if (renders.size() != rates.size() || referenceIndex >= renders.size()) {
        return report;
    }
    const std::vector<double> centres = thirdOctaveCentres(lowHz, highHz);
    std::vector<std::vector<double>> levels;
    std::size_t shortest = std::numeric_limits<std::size_t>::max();
    std::vector<std::vector<double>> resampled;
    for (std::size_t r = 0; r < renders.size(); ++r) {
        resampled.push_back(resampleByDft(renders[r], rates[r], commonRate));
        shortest = std::min(shortest, resampled.back().size());
    }
    std::size_t length = 1;
    while (length * 2 <= shortest) {
        length *= 2;
    }
    for (const std::vector<double>& render : resampled) {
        levels.push_back(thirdOctaveLevelsDb(render, commonRate, centres, length));
    }
    for (std::size_t r = 0; r < renders.size(); ++r) {
        double worst = 0.0;
        double worstHz = 0.0;
        for (std::size_t b = 0; b < centres.size(); ++b) {
            const double a = levels[r][b];
            const double ref = levels[referenceIndex][b];
            if (a < floorDb && ref < floorDb) {
                continue;
            }
            const double difference = std::fabs(a - ref);
            if (difference > worst) {
                worst = difference;
                worstHz = centres[b];
            }
        }
        report.rates.push_back(rates[r]);
        report.worstDifferenceDb.push_back(worst);
        report.worstBandHz.push_back(worstHz);
        report.worstDb = std::max(report.worstDb, worst);
    }
    return report;
}

} // namespace keel::testing::measure
