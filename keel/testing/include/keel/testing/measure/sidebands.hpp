#pragma once

#include <keel/testing/measure/fft.hpp>
#include <keel/testing/measure/region.hpp>
#include <keel/testing/measure/windows.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <span>
#include <utility>
#include <vector>

// The declared-partial sideband meter (the DSP roadmap's E1; the DSP library's OR-001 detector D2;
// docs/TESTING.md "Measurement kit"). A control evaluated once per block of P frames - a staircase where a ramp was
// meant - modulates every partial it touches, and the images sit at k * fs / P around each one. The meter looks for
// them there and nowhere else, so it needs no reference render. OR-001 measured it against the alternatives and it
// is the best reference-free detector on tonal material (limit of detection -51 to -94 dBFS), only -20 on kick
// steals and blind on noise, which has no partials. The DSP library's C4 redesign note (2026-10-06) is the
// specification: its numpy original, lab/or001/or001_detect.py (d2_setup, d2_stat), is the oracle.
//
// Per window of 10 ms (Blackman-Harris, hop 5 ms, zero-padded to at least 8 times its length) inside the event
// region: each declared partial that sounds in the window, at each declared harmonic, makes a band from h * fmin to
// h * fmax widened by the window's main lobe (4 bins, 400 Hz at 48 kHz); bands that overlap merge. The sideband bins
// are those within [c - hi, c - lo] or [c + lo, c + hi] of each centre c = k * fs / P, less every bin within 1 kHz of
// a partial band, inside (0, fs / 2). The statistic is the sideband power over the partial-band power, the largest
// over the windows. A threshold is calibrated, never assumed (OR-001's rule): the largest statistic over fault-free
// renders on calibration seeds, plus 1 dB, scored on other seeds.

namespace keel::testing::measure {

/// A partial the render is known to hold - declared from the control values that made it, never found from
/// spectral peaks (the C4 redesign note) - and which of its harmonics to watch.
struct DeclaredPartial {
    std::size_t on = 0;                                    ///< the first frame it sounds
    std::size_t off = std::numeric_limits<std::size_t>::max(); ///< the frame after its last
    double hz = 0.0;                                       ///< its frequency, when it holds still
    std::span<const double> trajectory;                    ///< or its frequency per frame (index = frame), when it moves
    std::vector<int> harmonics{1};                          ///< the harmonics to watch (1: the partial itself)
};

/// Where the meter looks. The defaults are OR-001's.
struct SidebandOptions {
    double sampleRate = 48000.0;
    double periodFrames = 32.0;   ///< P: the update period whose images are sought (a control tick, a host block)
    double windowSeconds = 0.010;
    double hopSeconds = 0.005;
    std::size_t zeroPad = 8;      ///< the FFT is at least this many times the window
    double mainLobeBins = 4.0;    ///< each band widened by this many window bins (sampleRate / window length each)
    double guardHz = 1000.0;      ///< sideband bins this close to a partial band are not counted
};

/// What the meter found.
struct SidebandReport {
    bool applicable = false;    ///< some declared partial sounds in some window of the region
    std::size_t windows = 0;    ///< the windows measured
    double worstRatioDb = -300.0; ///< sideband power over partial power, the largest over the windows
    std::size_t worstWindowBegin = 0;
};

namespace detail {

/// The partial bands of one window [begin, end): (lo, hi) in Hz, merged where they overlap.
[[nodiscard]] inline std::vector<std::pair<double, double>> partialBands(std::span<const DeclaredPartial> partials,
                                                                         std::size_t begin, std::size_t end,
                                                                         double widenHz) {
    std::vector<std::pair<double, double>> bands;
    for (const DeclaredPartial& partial : partials) {
        const std::size_t s = std::max(begin, partial.on);
        const std::size_t e = std::min(end, partial.off);
        if (e <= s) {
            continue;
        }
        double fmin = partial.hz;
        double fmax = partial.hz;
        if (!partial.trajectory.empty()) {
            const std::size_t last = std::min(e, partial.trajectory.size());
            if (last <= s) {
                continue;
            }
            const auto [lo, hi] = std::minmax_element(partial.trajectory.begin() + static_cast<std::ptrdiff_t>(s),
                                                      partial.trajectory.begin() + static_cast<std::ptrdiff_t>(last));
            fmin = *lo;
            fmax = *hi;
        }
        for (const int harmonic : partial.harmonics) {
            const double h = static_cast<double>(harmonic);
            bands.emplace_back(h * fmin - widenHz, h * fmax + widenHz);
        }
    }
    std::sort(bands.begin(), bands.end());
    std::vector<std::pair<double, double>> merged;
    for (const auto& band : bands) {
        if (!merged.empty() && band.first <= merged.back().second) {
            merged.back().second = std::max(merged.back().second, band.second);
        } else {
            merged.push_back(band);
        }
    }
    return merged;
}

} // namespace detail

/// Measures the images at k * fs / P around the declared partials, window by window over `region`.
[[nodiscard]] inline SidebandReport sidebands(std::span<const float> render, Region region,
                                              std::span<const DeclaredPartial> partials,
                                              const SidebandOptions& options = {}) {
    SidebandReport report;
    const double fs = options.sampleRate;
    if (!(fs > 0.0) || !(options.periodFrames > 0.0) || region.end > render.size() || region.end <= region.begin) {
        return report;
    }
    const auto length = static_cast<std::size_t>(std::lround(options.windowSeconds * fs));
    const auto hop = std::max<std::size_t>(1, static_cast<std::size_t>(std::lround(options.hopSeconds * fs)));
    if (length < 2 || length > render.size()) {
        return report;
    }
    const std::size_t nfft = fftSizeAtLeast(options.zeroPad * length);
    std::vector<std::size_t> starts;
    for (std::size_t a = region.begin; a + length <= region.end; a += hop) {
        starts.push_back(a);
    }
    if (starts.empty()) {
        const std::size_t centre = (region.begin + region.end) / 2;
        starts.push_back(std::min(centre > length / 2 ? centre - length / 2 : 0, render.size() - length));
    }
    const std::vector<double> window = blackmanHarrisWindow(length);
    const double binHz = fs / static_cast<double>(nfft);
    const double widen = options.mainLobeBins * fs / static_cast<double>(length);
    const double delta = fs / options.periodFrames;
    const std::size_t bins = nfft / 2 + 1;
    std::vector<unsigned char> partialMask(bins);
    std::vector<unsigned char> guardMask(bins);
    std::vector<unsigned char> sidebandMask(bins);
    double worst = -1.0;
    for (const std::size_t a : starts) {
        const std::vector<std::pair<double, double>> bands = detail::partialBands(partials, a, a + length, widen);
        if (bands.empty()) {
            continue; // no declared partial sounds in this window
        }
        std::fill(partialMask.begin(), partialMask.end(), static_cast<unsigned char>(0));
        std::fill(guardMask.begin(), guardMask.end(), static_cast<unsigned char>(0));
        std::fill(sidebandMask.begin(), sidebandMask.end(), static_cast<unsigned char>(0));
        for (const auto& [lo, hi] : bands) {
            const double low = std::max(lo, 0.0);
            const auto kmax = static_cast<std::size_t>((fs / 2.0 + hi) / delta) + 1;
            for (std::size_t k = 0; k < bins; ++k) {
                const double f = binHz * static_cast<double>(k);
                if (f >= lo && f <= hi) {
                    partialMask[k] = 1;
                }
                if (f >= lo - options.guardHz && f <= hi + options.guardHz) {
                    guardMask[k] = 1;
                }
                for (std::size_t image = 1; image <= kmax && sidebandMask[k] == 0; ++image) {
                    const double c = delta * static_cast<double>(image);
                    if ((f >= c - hi && f <= c - low) || (f >= c + low && f <= c + hi)) {
                        sidebandMask[k] = 1;
                    }
                }
            }
        }
        const std::vector<double> power = powerSpectrum(render.subspan(a, length), nfft, window);
        double partialPower = 0.0;
        double sidebandPower = 0.0;
        for (std::size_t k = 0; k < bins; ++k) {
            const double f = binHz * static_cast<double>(k);
            partialPower += partialMask[k] != 0 ? power[k] : 0.0;
            const bool counted = sidebandMask[k] != 0 && guardMask[k] == 0 && f > 0.0 && f < fs / 2.0;
            sidebandPower += counted ? power[k] : 0.0;
        }
        const double ratio = sidebandPower / std::max(partialPower, 1e-300);
        report.windows += 1;
        if (ratio > worst) {
            worst = ratio;
            report.worstWindowBegin = a;
        }
    }
    report.applicable = report.windows > 0;
    report.worstRatioDb = report.applicable ? powerRatioDb(worst, 1.0) : -300.0;
    return report;
}

/// OR-001's threshold rule: the largest statistic over fault-free renders on calibration seeds, plus `marginDb`
/// (1 dB). Score false positives on seeds disjoint from these; calibrating and scoring on the same seeds was the
/// first draft's error.
[[nodiscard]] inline double calibratedThresholdDb(std::span<const double> faultFreeStatisticsDb, double marginDb = 1.0) {
    double largest = -300.0;
    for (const double statistic : faultFreeStatisticsDb) {
        largest = std::max(largest, statistic);
    }
    return largest + marginDb;
}

} // namespace keel::testing::measure
