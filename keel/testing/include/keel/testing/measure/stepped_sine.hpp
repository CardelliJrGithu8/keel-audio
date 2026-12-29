#pragma once

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <functional>
#include <numbers>
#include <span>
#include <vector>

// Stepped-sine magnitude and phase against an analytic transfer function (KR-04 of the Electrical Abstractions work,
// 2026-12-10; docs/TESTING.md "Measurement kit"). For each point of a sweep the unit is driven by a sine, allowed to
// settle, and the output's component at the drive frequency is divided by the input's. Every point sits on a whole
// number of cycles of the analysis window, so the projection is exact: DC, harmonics and any other whole-cycle tone
// are orthogonal to it, and no window is needed. What is measured is the unit's response at that frequency and that
// level; a nonlinear unit is measured at a level where it is linear, and the caller chooses it.

namespace keel::testing::measure {

/// Renders the unit under test: returns its output to `input`, sample for sample (the same length). The unit starts
/// from its reset state for each call.
using UnitRenderer = std::function<std::vector<double>(std::span<const double> input)>;

/// The response the unit is expected to have at `hz`, as a complex gain.
using TransferFunction = std::function<std::complex<double>(double hz)>;

/// The component of `samples[begin, begin + length)` at `cycles` whole cycles per `length` samples: the sum of
/// x[n] e^(-2 pi i cycles (n - begin) / length). Dividing the output's by the input's gives the gain at that frequency.
[[nodiscard]] inline std::complex<double> componentAt(std::span<const double> samples, std::size_t begin,
                                                      std::size_t length, std::size_t cycles) {
    std::complex<double> sum{0.0, 0.0};
    if (length == 0 || begin + length > samples.size()) {
        return sum;
    }
    for (std::size_t n = 0; n < length; ++n) {
        // The angle from the exact fraction (cycles * n mod length) / length, so it never accumulates error.
        const double turn = static_cast<double>((cycles * n) % length) / static_cast<double>(length);
        const double angle = -2.0 * std::numbers::pi * turn;
        sum += samples[begin + n] * std::complex<double>(std::cos(angle), std::sin(angle));
    }
    return sum;
}

/// A phase difference in degrees, wrapped to (-180, 180].
[[nodiscard]] inline double wrapDegrees(double degrees) noexcept {
    double wrapped = std::fmod(degrees, 360.0);
    if (wrapped <= -180.0) {
        wrapped += 360.0;
    } else if (wrapped > 180.0) {
        wrapped -= 360.0;
    }
    return wrapped;
}

struct SteppedSineSettings {
    double sampleRate = 48000.0;
    double lowHz = 20.0;              ///< the pass band's lower end
    double highHz = 20000.0;          ///< its upper end, lowered to 0.4 fs when that is less
    std::size_t points = 31;          ///< log-spaced across the band, each moved to the nearest whole-cycle frequency
    double amplitude = 0.1;           ///< the drive's peak
    double settleSeconds = 0.25;      ///< rendered before the analysis window, and not measured
    double analysisSeconds = 0.25;    ///< the analysis window; its reciprocal is the frequency grid
    double delayFrames = 0.0;         ///< a pure delay the unit declares (its latency), removed from the measured phase
    double toleranceDb = 0.01;        ///< pass when every judged point's magnitude error is within this
    double toleranceDegrees = 0.1;    ///< and its phase error within this
    double judgeAboveDb = -80.0;      ///< points where the expected gain is below this are reported, not judged
};

struct SteppedSinePoint {
    double hz = 0.0;
    double measuredDb = 0.0;
    double expectedDb = 0.0;
    double errorDb = 0.0;             ///< measured minus expected
    double measuredDegrees = 0.0;     ///< with the declared delay removed
    double expectedDegrees = 0.0;
    double errorDegrees = 0.0;        ///< measured minus expected, wrapped to (-180, 180]
    bool judged = false;              ///< false where the expected gain is below `judgeAboveDb`
};

struct SteppedSineReport {
    bool valid = false;               ///< usable settings, and the renderer returned what it was given
    bool pass = false;                ///< valid, at least one point judged, and every judged point within both tolerances
    std::size_t judgedPoints = 0;
    double bandLowHz = 0.0;           ///< the band measured, after the 0.4 fs limit
    double bandHighHz = 0.0;
    double worstErrorDb = 0.0;        ///< the largest |error| in dB over judged points, and where
    double worstErrorDbHz = 0.0;
    double worstErrorDegrees = 0.0;   ///< the largest |error| in degrees over judged points, and where
    double worstErrorDegreesHz = 0.0;
    std::vector<SteppedSinePoint> points;
};

/// Measures `render`'s magnitude and phase against `expected` across the settings' band.
[[nodiscard]] inline SteppedSineReport steppedSine(const UnitRenderer& render, const TransferFunction& expected,
                                                   const SteppedSineSettings& settings) {
    SteppedSineReport report;
    const double fs = settings.sampleRate;
    if (!render || !expected || !(fs > 0.0) || settings.points == 0 || !(settings.amplitude > 0.0) ||
        !(settings.analysisSeconds > 0.0) || !(settings.settleSeconds >= 0.0) || !(settings.lowHz > 0.0)) {
        return report;
    }
    const auto analysis = static_cast<std::size_t>(std::llround(settings.analysisSeconds * fs));
    const auto settle = static_cast<std::size_t>(std::llround(settings.settleSeconds * fs));
    report.bandLowHz = settings.lowHz;
    report.bandHighHz = std::min(settings.highHz, 0.4 * fs);
    if (analysis < 4 || !(report.bandHighHz > report.bandLowHz)) {
        return report;
    }
    // The frequency grid is fs / analysis. Each point is moved to the nearest whole number of cycles inside the
    // band; points that land on the same frequency are measured once.
    const double grid = fs / static_cast<double>(analysis);
    const auto lowest = static_cast<std::size_t>(std::ceil(report.bandLowHz / grid - 1e-9));
    const auto highest = static_cast<std::size_t>(std::floor(report.bandHighHz / grid + 1e-9));
    if (lowest == 0 || highest < lowest) {
        return report;
    }
    std::vector<std::size_t> cycles;
    for (std::size_t i = 0; i < settings.points; ++i) {
        const double t = settings.points == 1 ? 0.0 : static_cast<double>(i) / static_cast<double>(settings.points - 1);
        const double hz = report.bandLowHz * std::pow(report.bandHighHz / report.bandLowHz, t);
        const auto k = std::clamp(static_cast<std::size_t>(std::llround(hz / grid)), lowest, highest);
        if (cycles.empty() || cycles.back() != k) {
            cycles.push_back(k);
        }
    }
    std::vector<double> input(settle + analysis);
    bool nonFinite = false; // a judged point whose gain or expectation is not a number fails the run
    for (const std::size_t k : cycles) {
        for (std::size_t n = 0; n < input.size(); ++n) {
            const double turn = static_cast<double>((k * n) % analysis) / static_cast<double>(analysis);
            input[n] = settings.amplitude * std::sin(2.0 * std::numbers::pi * turn);
        }
        const std::vector<double> output = render(input);
        if (output.size() != input.size()) {
            report.points.clear();
            return report;
        }
        SteppedSinePoint point;
        point.hz = grid * static_cast<double>(k);
        const std::complex<double> in = componentAt(input, settle, analysis, k);
        const std::complex<double> out = componentAt(output, settle, analysis, k);
        const std::complex<double> gain = out / in;
        const std::complex<double> want = expected(point.hz);
        point.measuredDb = 20.0 * std::log10(std::abs(gain));
        point.expectedDb = 20.0 * std::log10(std::abs(want));
        point.errorDb = point.measuredDb - point.expectedDb;
        // A delay of D frames turns the phase by -2 pi f D / fs; the declared one is added back.
        const double delayDegrees = 360.0 * point.hz * settings.delayFrames / fs;
        point.measuredDegrees = wrapDegrees(std::arg(gain) * 180.0 / std::numbers::pi + delayDegrees);
        point.expectedDegrees = std::arg(want) * 180.0 / std::numbers::pi;
        point.errorDegrees = wrapDegrees(point.measuredDegrees - point.expectedDegrees);
        point.judged = !(point.expectedDb < settings.judgeAboveDb);
        report.judgedPoints += point.judged ? 1 : 0;
        if (point.judged && !(std::isfinite(point.errorDb) && std::isfinite(point.errorDegrees))) {
            nonFinite = true;
        }
        if (point.judged && std::fabs(point.errorDb) > std::fabs(report.worstErrorDb)) {
            report.worstErrorDb = point.errorDb;
            report.worstErrorDbHz = point.hz;
        }
        if (point.judged && std::fabs(point.errorDegrees) > std::fabs(report.worstErrorDegrees)) {
            report.worstErrorDegrees = point.errorDegrees;
            report.worstErrorDegreesHz = point.hz;
        }
        report.points.push_back(point);
    }
    report.valid = true;
    report.pass = !nonFinite && report.judgedPoints > 0 && std::fabs(report.worstErrorDb) <= settings.toleranceDb &&
                  std::fabs(report.worstErrorDegrees) <= settings.toleranceDegrees;
    return report;
}

} // namespace keel::testing::measure
