#pragma once

#include <keel/testing/measure/fft.hpp>
#include <keel/testing/measure/region.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <vector>

// The counterfactual null (the DSP roadmap's E1; the DSP library's OR-001 detector D4; docs/TESTING.md
// "Measurement kit"): a render against a twin - an independent implementation of what the unit is meant to do,
// sharing its semantics but not its code - aligned by an integer and, optionally, a fractional delay, and the
// residual reported over the event region. OR-001's findings bound how it is used:
//  - the twin decides the result: the limit of detection is the twin gap, max |correct - twin| over the region, and
//    a gate's threshold is 2 x that gap (OR-001: the constant is 2, not 3);
//  - a "twin" that is the correct render itself makes any gate pass by construction (OR-001's F3);
//  - it is the one detector that sees static defects (a fixed-sample delay, a half-sample delay), which no
//    reference-free detector can.

namespace keel::testing::measure {

/// How the twin is aligned with the render before the residual is taken.
struct NullOptions {
    std::int64_t maxLag = 0;      ///< integer delays tried, -maxLag .. maxLag (0: none)
    bool fractional = false;      ///< then a fractional delay in (-1, 1) samples, by a windowed sinc
    std::size_t sincHalfWidth = 32; ///< taps either side of the fractional delay's centre
};

/// What the null found. Levels are in dB relative to full scale (a peak of 1.0) or to the twin's RMS.
struct NullReport {
    bool valid = false;           ///< a region inside both signals, with at least one frame
    std::int64_t lag = 0;         ///< the render matched twin[n - lag]: a positive lag means the render is later
    double fraction = 0.0;        ///< and a further fraction of a sample, when searched
    double peakResidual = 0.0;    ///< max |render - aligned twin| over the region (OR-001's D4 statistic)
    double peakResidualDbfs = -300.0;
    double rmsResidualDb = -300.0; ///< the residual's RMS relative to the aligned twin's, over the region
};

namespace detail {

/// twin[position] for a real position, by a Hann-windowed sinc of `halfWidth` taps either side; 0 outside.
[[nodiscard]] inline double sincSample(std::span<const float> twin, double position, std::size_t halfWidth) {
    const auto centre = static_cast<std::int64_t>(std::floor(position));
    const double frac = position - static_cast<double>(centre);
    if (frac == 0.0) {
        const bool inside = centre >= 0 && centre < static_cast<std::int64_t>(twin.size());
        return inside ? static_cast<double>(twin[static_cast<std::size_t>(centre)]) : 0.0;
    }
    const auto half = static_cast<std::int64_t>(halfWidth);
    double sum = 0.0;
    for (std::int64_t t = -half + 1; t <= half; ++t) {
        const std::int64_t index = centre + t;
        if (index < 0 || index >= static_cast<std::int64_t>(twin.size())) {
            continue;
        }
        const double x = static_cast<double>(t) - frac;
        const double sinc = std::sin(std::numbers::pi * x) / (std::numbers::pi * x);
        const double window = 0.5 + 0.5 * std::cos(std::numbers::pi * x / static_cast<double>(half));
        sum += static_cast<double>(twin[static_cast<std::size_t>(index)]) * sinc * window;
    }
    return sum;
}

/// The residual's power over the region with the twin at delay `delay` (render[n] against twin[n - delay]).
[[nodiscard]] inline double residualPower(std::span<const float> render, std::span<const float> twin, Region region,
                                          double delay, std::size_t halfWidth) {
    double sum = 0.0;
    for (std::size_t n = region.begin; n < region.end; ++n) {
        const double aligned = sincSample(twin, static_cast<double>(n) - delay, halfWidth);
        const double e = static_cast<double>(render[n]) - aligned;
        sum += e * e;
    }
    return sum;
}

} // namespace detail

/// Nulls `render` against `twin` over `region` (which must lie inside both). With options.maxLag > 0 the integer
/// delay that minimises the residual's power is taken; with options.fractional, a golden-section search then finds
/// the fraction in (-1, 1) around it that minimises it further. Exactly aligned signals give a residual of 0.
[[nodiscard]] inline NullReport nullTest(std::span<const float> render, std::span<const float> twin, Region region,
                                         NullOptions options = {}) {
    NullReport report;
    if (region.end <= region.begin || region.end > render.size() || region.end > twin.size()) {
        return report;
    }
    const std::size_t width = options.sincHalfWidth == 0 ? 1 : options.sincHalfWidth;
    double best = detail::residualPower(render, twin, region, 0.0, width);
    for (std::int64_t lag = -options.maxLag; lag <= options.maxLag; ++lag) {
        if (lag == 0) {
            continue;
        }
        const double power = detail::residualPower(render, twin, region, static_cast<double>(lag), width);
        if (power < best) {
            best = power;
            report.lag = lag;
        }
    }
    double delay = static_cast<double>(report.lag);
    if (options.fractional) {
        // Golden-section search over (lag - 1, lag + 1); the residual's power is unimodal near the true delay.
        constexpr double kInvPhi = 0.6180339887498949;
        double lo = delay - 1.0;
        double hi = delay + 1.0;
        double a = hi - kInvPhi * (hi - lo);
        double b = lo + kInvPhi * (hi - lo);
        double fa = detail::residualPower(render, twin, region, a, width);
        double fb = detail::residualPower(render, twin, region, b, width);
        for (int iteration = 0; iteration < 60 && hi - lo > 1e-9; ++iteration) {
            if (fa < fb) {
                hi = b;
                b = a;
                fb = fa;
                a = hi - kInvPhi * (hi - lo);
                fa = detail::residualPower(render, twin, region, a, width);
            } else {
                lo = a;
                a = b;
                fa = fb;
                b = lo + kInvPhi * (hi - lo);
                fb = detail::residualPower(render, twin, region, b, width);
            }
        }
        const double candidate = 0.5 * (lo + hi);
        if (detail::residualPower(render, twin, region, candidate, width) < best) {
            delay = candidate;
            report.fraction = candidate - static_cast<double>(report.lag);
        }
    }
    double peak = 0.0;
    double residual = 0.0;
    double reference = 0.0;
    for (std::size_t n = region.begin; n < region.end; ++n) {
        const double aligned = detail::sincSample(twin, static_cast<double>(n) - delay, width);
        const double e = static_cast<double>(render[n]) - aligned;
        peak = std::max(peak, std::fabs(e));
        residual += e * e;
        reference += aligned * aligned;
    }
    report.valid = true;
    report.peakResidual = peak;
    report.peakResidualDbfs = peak > 0.0 ? std::max(-300.0, 20.0 * std::log10(peak)) : -300.0;
    report.rmsResidualDb = powerRatioDb(residual, reference);
    return report;
}

/// OR-001's twin gap: max |correct - twin| over the region, the twin unaligned. A counterfactual gate's limit of
/// detection, and twice it its threshold.
[[nodiscard]] inline double twinGap(std::span<const float> correct, std::span<const float> twin, Region region) {
    double gap = 0.0;
    const std::size_t end = std::min({region.end, correct.size(), twin.size()});
    for (std::size_t n = region.begin; n < end; ++n) {
        gap = std::max(gap, std::fabs(static_cast<double>(correct[n]) - static_cast<double>(twin[n])));
    }
    return gap;
}

} // namespace keel::testing::measure
