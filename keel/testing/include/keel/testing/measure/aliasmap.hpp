#pragma once

#include <keel/testing/measure/fft.hpp>
#include <keel/testing/measure/harmonics.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <span>
#include <vector>

// The swept alias map against an oversampled reference (the DSP roadmap's E1; docs/TESTING.md "Measurement kit").
// A unit is rendered on a coherent tone at the base rate and at `oversample` times it, for each tone of a sweep. In
// the base render, power off the harmonic bins below the base Nyquist is alias or noise (harmonics.hpp); in the
// oversampled render, cut to the same band, it is whatever the unit puts there that is not alias - noise, a ring
// modulator's sidebands, its own aliases from `oversample` times higher up. What the base rate adds beyond the
// reference is its aliasing, measured rather than assumed, at every tone of the sweep.

namespace keel::testing::measure {

/// Renders the unit under test for one tone: `frames` samples at `rate` of a sine on bin `bin` of a `frames`-point
/// analysis (so a whole number of its periods), returning the unit's output, `frames` samples long. The fixture
/// chooses the tone's level and lets the unit settle before the samples it returns.
using ToneRenderer = std::function<std::vector<float>(double rate, std::size_t frames, std::size_t bin)>;

/// One tone of the map. Levels are power ratios in dB relative to the tone's fundamental in the same render.
struct AliasMapPoint {
    double hz = 0.0;
    std::size_t bin = 0;
    double baseInharmonicDb = -300.0;      ///< off the harmonic bins below the base Nyquist, at the base rate
    double referenceInharmonicDb = -300.0; ///< the same band of the oversampled render
    double aliasDb = -300.0;               ///< the power the base rate adds beyond the reference: its aliases
};

/// Maps the unit's aliasing across `tonesHz`: each tone on the odd bin nearest it of an `frames`-point analysis
/// (`frames` a power of two), rendered at `rate` and at `oversample` times it.
[[nodiscard]] inline std::vector<AliasMapPoint> aliasMap(const ToneRenderer& render, double rate, std::size_t frames,
                                                          std::span<const double> tonesHz, std::size_t oversample = 8) {
    std::vector<AliasMapPoint> map;
    if (!render || !isFftSize(frames) || oversample < 2 || !isFftSize(oversample)) {
        return map;
    }
    for (const double hz : tonesHz) {
        AliasMapPoint point;
        point.bin = oddBinNear(rate, frames, hz);
        point.hz = binFrequency(rate, frames, point.bin);
        const std::vector<float> base = render(rate, frames, point.bin);
        const std::vector<float> reference = render(rate * static_cast<double>(oversample), frames * oversample, point.bin);
        if (base.size() != frames || reference.size() != frames * oversample) {
            map.push_back(point);
            continue;
        }
        point.baseInharmonicDb = harmonics(base, point.bin, rate).inharmonicDb;
        // The reference's bins 1 .. frames / 2 are the base band; the harmonics of the tone sit on multiples of
        // `bin` there as in the base render, and the reference's fundamental is its bin `bin`.
        const std::vector<double> power = powerSpectrum(reference, reference.size());
        double inharmonic = 0.0;
        for (std::size_t k = 1; k <= frames / 2; ++k) {
            inharmonic += k % point.bin == 0 ? 0.0 : power[k];
        }
        point.referenceInharmonicDb = powerRatioDb(inharmonic, power[point.bin]);
        const auto ratio = [](double db) { return db <= -300.0 ? 0.0 : std::pow(10.0, db / 10.0); };
        const double excess = ratio(point.baseInharmonicDb) - ratio(point.referenceInharmonicDb);
        point.aliasDb = powerRatioDb(std::max(excess, 0.0), 1.0);
        map.push_back(point);
    }
    return map;
}

} // namespace keel::testing::measure
