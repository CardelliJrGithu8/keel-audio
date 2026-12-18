#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numbers>
#include <span>
#include <vector>

// Comparison against a high-rate reference (KR-04 of the Electrical Abstractions work, 2026-12-10; docs/TESTING.md
// "Measurement kit"). A unit's output at fs is compared with a reference of the same input computed at R times fs -
// a circuit solved at a fine step, say - and with that reference computed again at 2R. Both sides pass through one
// declared lowpass, designed in Hz and applied at each side's own rate, so the comparison covers the band the
// declaration names and nothing above it: the reference's content beyond fs / 2 cannot alias into the comparison,
// and the unit's own content between the cutoff and fs / 2 is not scored. The reference is then read at every R-th
// sample. The errors are relative to the fundamental's amplitude in the filtered reference.
//
// The refinement check asks whether the reference itself has converged. The verdict uses the distance between the
// filtered reference and the filtered refined one, not the change in the two results: the largest error of a
// comparison can stay put while the reference moves under it, and the distance bounds the change in either result
// (|worst(a) - worst(b)| <= max |a - b|, and likewise for RMS). A reference that moves by a tenth of a tolerance or
// more leaves the result inconclusive; so does a missing refined reference.

namespace keel::testing::measure {

/// The lowpass both sides of a comparison pass through: flat to `cutoffHz`, down by `stopbandDb` from
/// `cutoffHz + transitionHz`. A Kaiser-windowed sinc, zero phase, unity gain at DC.
struct DeclaredLowpass {
    double cutoffHz = 20000.0;
    double transitionHz = 2000.0;
    double stopbandDb = 120.0;
};

/// The odd-length, zero-phase taps of `lowpass` at `rate`: h[0] is the tap at -(size - 1) / 2. Empty when the
/// declaration does not fit below rate / 2.
[[nodiscard]] inline std::vector<double> declaredLowpassTaps(const DeclaredLowpass& lowpass, double rate) {
    if (!(rate > 0.0) || !(lowpass.cutoffHz > 0.0) || !(lowpass.transitionHz > 0.0) ||
        !(lowpass.cutoffHz + lowpass.transitionHz <= 0.5 * rate) || !(lowpass.stopbandDb >= 21.0)) {
        return {};
    }
    const double a = lowpass.stopbandDb;
    const double beta = a > 50.0 ? 0.1102 * (a - 8.7) : 0.5842 * std::pow(a - 21.0, 0.4) + 0.07886 * (a - 21.0);
    // Kaiser's estimate of the order for a transition of `transitionHz` at `rate`.
    const double width = 2.0 * std::numbers::pi * lowpass.transitionHz / rate;
    auto half = static_cast<std::size_t>(std::ceil((a - 7.95) / (2.285 * width) / 2.0));
    half = std::max<std::size_t>(half, 1);
    const auto besselI0 = [](double x) {
        double sum = 1.0;
        double term = 1.0;
        for (int k = 1; k < 200; ++k) {
            term *= (x / (2.0 * k)) * (x / (2.0 * k));
            sum += term;
            if (term < sum * 1e-17) {
                break;
            }
        }
        return sum;
    };
    const double centre = (lowpass.cutoffHz + 0.5 * lowpass.transitionHz) / rate; // cycles per sample
    const double norm = besselI0(beta);
    std::vector<double> taps(2 * half + 1);
    double sum = 0.0;
    for (std::size_t i = 0; i < taps.size(); ++i) {
        const double m = static_cast<double>(i) - static_cast<double>(half);
        const double sinc = m == 0.0 ? 2.0 * centre : std::sin(2.0 * std::numbers::pi * centre * m) / (std::numbers::pi * m);
        const double r = m / static_cast<double>(half);
        taps[i] = sinc * besselI0(beta * std::sqrt(std::max(0.0, 1.0 - r * r))) / norm;
        sum += taps[i];
    }
    for (double& t : taps) {
        t /= sum;
    }
    return taps;
}

struct ReferenceCompareSettings {
    double sampleRate = 48000.0;       ///< the unit's rate
    std::size_t referenceFactor = 0;   ///< R: the reference runs at R x sampleRate, the refined one at 2R
    DeclaredLowpass lowpass;
    double fundamentalHz = 0.0;        ///< the drive's frequency; its amplitude in the filtered reference is the scale
    std::size_t begin = 0;             ///< the compared region, in the unit's frames of the reference's time line
    std::size_t length = 0;
    std::size_t unitDelayFrames = 0;   ///< the unit's latency: its frame n + delay holds the reference's time n / fs
    double worstTolerance = 1e-3;      ///< pass when the worst error over the fundamental's amplitude is within this
    double rmsTolerance = 1e-4;        ///< and the RMS error over it within this
};

struct ReferenceCompareReport {
    bool valid = false;                ///< usable settings; every buffer covers the region and the lowpass around it
    bool refinementChecked = false;    ///< a refined reference was supplied and compared
    bool inconclusive = true;          ///< the reference has not been shown to converge: refinement missing or moved
    bool withinTolerance = false;      ///< the errors are within both tolerances, whatever the refinement says
    bool pass = false;                 ///< valid, conclusive and within tolerance
    double fundamentalAmplitude = 0.0; ///< in the filtered reference over the region (least squares, with DC)
    double worstError = 0.0;           ///< max |unit - reference| over the amplitude
    double rmsError = 0.0;             ///< RMS of the same
    std::size_t worstFrame = 0;        ///< where the worst is, in the reference's frames
    double refinementWorstChange = 0.0; ///< max |reference - refined| over the amplitude
    double refinementRmsChange = 0.0;   ///< RMS of the same
    double refinedWorstError = 0.0;     ///< the comparison redone against the refined reference, for the record
    double refinedRmsError = 0.0;
    std::size_t unitTaps = 0;          ///< the declared lowpass's length at each rate
    std::size_t referenceTaps = 0;
};

namespace detail {

/// The zero-phase filter's output at `index`, or false when the taps reach outside `samples`.
inline bool filteredAt(std::span<const double> samples, const std::vector<double>& taps, std::size_t index, double& out) {
    const std::size_t half = taps.size() / 2;
    if (taps.empty() || index < half || index + half >= samples.size()) {
        return false;
    }
    double acc = 0.0;
    const std::size_t first = index - half;
    for (std::size_t i = 0; i < taps.size(); ++i) {
        acc += taps[i] * samples[first + i];
    }
    out = acc;
    return true;
}

/// `samples` filtered by `taps` at index (begin + n) * step for n in [0, length): empty when any reaches outside.
inline std::vector<double> filteredRegion(std::span<const double> samples, const std::vector<double>& taps,
                                          std::size_t begin, std::size_t length, std::size_t step, std::size_t offset) {
    std::vector<double> out(length);
    for (std::size_t n = 0; n < length; ++n) {
        if (!filteredAt(samples, taps, (begin + n) * step + offset, out[n])) {
            return {};
        }
    }
    return out;
}

} // namespace detail

/// Compares `unit` (at the settings' rate) with `reference` (at R times it) and, for the refinement check, with
/// `refined` (at 2R; empty when there is none, which leaves the result inconclusive).
[[nodiscard]] inline ReferenceCompareReport compareToReference(std::span<const double> unit,
                                                               std::span<const double> reference,
                                                               std::span<const double> refined,
                                                               const ReferenceCompareSettings& settings) {
    ReferenceCompareReport report;
    const double fs = settings.sampleRate;
    const std::size_t factor = settings.referenceFactor;
    if (!(fs > 0.0) || factor == 0 || settings.length < 2 || !(settings.fundamentalHz > 0.0) ||
        !(settings.worstTolerance > 0.0) || !(settings.rmsTolerance > 0.0)) {
        return report;
    }
    const std::vector<double> unitTaps = declaredLowpassTaps(settings.lowpass, fs);
    const std::vector<double> referenceTaps = declaredLowpassTaps(settings.lowpass, fs * static_cast<double>(factor));
    report.unitTaps = unitTaps.size();
    report.referenceTaps = referenceTaps.size();
    const std::vector<double> u =
        detail::filteredRegion(unit, unitTaps, settings.begin, settings.length, 1, settings.unitDelayFrames);
    const std::vector<double> r = detail::filteredRegion(reference, referenceTaps, settings.begin, settings.length, factor, 0);
    if (u.empty() || r.empty()) {
        return report;
    }
    // The fundamental's amplitude in the filtered reference: least squares on cos, sin and a constant.
    double m[3][3] = {};
    double v[3] = {};
    for (std::size_t n = 0; n < settings.length; ++n) {
        const double phase = 2.0 * std::numbers::pi * settings.fundamentalHz * static_cast<double>(settings.begin + n) / fs;
        const double basis[3] = {std::cos(phase), std::sin(phase), 1.0};
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) {
                m[i][j] += basis[i] * basis[j];
            }
            v[i] += basis[i] * r[n];
        }
    }
    const auto det3 = [](const double a[3][3]) {
        return a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
               a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
    };
    const double det = det3(m);
    double coefficient[2] = {};
    for (int c = 0; c < 2; ++c) {
        double replaced[3][3];
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) {
                replaced[i][j] = j == c ? v[i] : m[i][j];
            }
        }
        coefficient[c] = det != 0.0 ? det3(replaced) / det : 0.0;
    }
    report.fundamentalAmplitude = std::hypot(coefficient[0], coefficient[1]);
    if (!(report.fundamentalAmplitude > 0.0) || !std::isfinite(report.fundamentalAmplitude)) {
        return report;
    }
    const double scale = 1.0 / report.fundamentalAmplitude;
    const auto distance = [&](const std::vector<double>& a, const std::vector<double>& b, double& worst, double& rms,
                              std::size_t* where) {
        double sumSquares = 0.0;
        worst = 0.0;
        bool finite = true;
        for (std::size_t n = 0; n < a.size(); ++n) {
            const double e = std::fabs(a[n] - b[n]) * scale;
            finite = finite && std::isfinite(e);
            if (e > worst) {
                worst = e;
                if (where != nullptr) {
                    *where = settings.begin + n;
                }
            }
            sumSquares += e * e;
        }
        rms = std::sqrt(sumSquares / static_cast<double>(a.size()));
        if (!finite) {
            worst = rms = std::numeric_limits<double>::infinity();
        }
    };
    distance(u, r, report.worstError, report.rmsError, &report.worstFrame);
    report.valid = true;
    report.withinTolerance = report.worstError <= settings.worstTolerance && report.rmsError <= settings.rmsTolerance;
    if (!refined.empty()) {
        const std::vector<double> refinedTaps =
            declaredLowpassTaps(settings.lowpass, fs * static_cast<double>(2 * factor));
        const std::vector<double> f =
            detail::filteredRegion(refined, refinedTaps, settings.begin, settings.length, 2 * factor, 0);
        if (f.empty()) {
            report.valid = false;
            report.withinTolerance = false;
            return report;
        }
        report.refinementChecked = true;
        distance(r, f, report.refinementWorstChange, report.refinementRmsChange, nullptr);
        distance(u, f, report.refinedWorstError, report.refinedRmsError, nullptr);
        report.inconclusive = !(report.refinementWorstChange < 0.1 * settings.worstTolerance &&
                                report.refinementRmsChange < 0.1 * settings.rmsTolerance);
    }
    report.pass = report.valid && !report.inconclusive && report.withinTolerance;
    return report;
}

} // namespace keel::testing::measure
