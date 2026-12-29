#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <span>
#include <vector>

// A band-limited level, for the conformance templates' liveness checks (RS-9, docs/TESTING.md), part of the
// measurement kit since 2026-10-06 (the DSP roadmap's E1; tests/conformance/common/band_level.hpp forwards here, so
// the templates read it as they always did). Self-contained on purpose: this header is compiled into every
// product's conformance test, and a measurement that reached for keel::dsp would put a link dependency on tests
// that do not otherwise have one.
//
// The measure: the last N samples of a render, where N is the largest power of two at or below its
// length, capped at 4096; Hann-windowed; the DFT bins inside the band summed by Goertzel; reported
// as the mean square of the band-limited signal in decibels, so a full-scale sine inside the band
// reads about -3 dB and silence reports kSilentDb. It is deterministic, and identical for two
// renders of the same length - which is what the checks compare.
//
// N is the WHOLE render when the render's own length is a power of two at or below the cap: 2048
// frames are measured entire, start included. A caller that needs the start left out makes the
// render longer - 3000 frames measure the last 2048, which is frames 952 onward. Said explicitly
// because the first version of this comment claimed a tail was always taken, which flattered the
// code rather than describing it.
//
// THE CAP IS 4096 AND IT BOUNDS BOTH THE COST AND THE RESOLUTION. Goertzel costs one pass over the
// window per bin, so the work is bins x N: at 48 kHz over 200 Hz to 24 kHz, N = 4096 is about 8
// million multiply-adds per channel per render, and N = 32768 would be 530 million - minutes per
// model, for a test every product runs. So a render longer than 4096 frames moves the window LATER,
// which is what a slow onset needs, and does not make it longer: the resolution stays sampleRate/N,
// 11.7 Hz at 48 kHz, and a declared 200 Hz edge lands at 211 Hz however long the render is. A model
// that needs a sharper edge than that cannot get it from this measure; a band-pass filter in the
// time domain could, at O(N) for any window and with soft edges instead of quantised ones, and that
// is the way to take if one ever needs it.

namespace keel::testing {

/// What a render with no energy in the band reports. Far enough below anything real that a
/// difference against it is meaningless, which is why the checks say so rather than subtracting.
inline constexpr double kSilentDb = -300.0;

/// The number of samples `bandLevelDb` measures out of a render of `frames`: the largest power of
/// two at or below it, capped at 4096. Callers print it, because how long the window is and where
/// it starts is the first thing a surprising level makes somebody ask.
[[nodiscard]] inline std::size_t bandWindowFrames(std::size_t frames) noexcept {
    std::size_t n = 1;
    while (n * 2 <= frames && n < 4096) {
        n *= 2;
    }
    return n;
}

/// The level of `samples` inside [lowHz, highHz], in decibels. Fewer than 64 samples, a band with
/// no bins in it, or a band that holds only the DC bin reports kSilentDb.
///
/// The band's edges land on bins of width sampleRate/N: the first bin included is
/// ceil(lowHz x N / sampleRate), so at 48 kHz with N = 2048 a declared 200 Hz is really 211 Hz, and
/// with N at its 4096 cap it is 210.9 Hz. Lengthening the render past the cap moves the window but
/// does not sharpen the edge.
[[nodiscard]] inline double bandLevelDb(std::span<const float> samples, double sampleRate, double lowHz,
                                        double highHz) {
    const std::size_t n = bandWindowFrames(samples.size());
    if (n < 64 || !(sampleRate > 0.0)) {
        return kSilentDb;
    }
    const std::span<const float> tail = samples.last(n);
    std::vector<double> windowed(n);
    double windowPower = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const double phase = 2.0 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(n - 1);
        const double w = 0.5 - 0.5 * std::cos(phase);
        const double sample = static_cast<double>(tail[i]);
        // A render that has gone non-finite is not a level; the checks above this see kSilentDb and
        // say what they found rather than propagating a NaN into a comparison.
        if (!std::isfinite(sample)) {
            return kSilentDb;
        }
        windowed[i] = w * sample;
        windowPower += w * w;
    }
    const double binHz = sampleRate / static_cast<double>(n);
    const std::size_t first = std::max<std::size_t>(
        static_cast<std::size_t>(std::ceil(std::max(lowHz, 0.0) / binHz)), 1); // never DC: an offset is not a level
    const std::size_t last = std::min<std::size_t>(static_cast<std::size_t>(std::floor(std::max(highHz, 0.0) / binHz)), n / 2);
    if (first > last || !(windowPower > 0.0)) {
        return kSilentDb;
    }
    double total = 0.0;
    for (std::size_t k = first; k <= last; ++k) {
        const double omega = 2.0 * std::numbers::pi * static_cast<double>(k) / static_cast<double>(n);
        const double coefficient = 2.0 * std::cos(omega);
        double s1 = 0.0;
        double s2 = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            const double s0 = windowed[i] + coefficient * s1 - s2;
            s2 = s1;
            s1 = s0;
        }
        const double power = s1 * s1 + s2 * s2 - coefficient * s1 * s2;
        // Every bin but Nyquist stands for a positive and a negative frequency.
        total += k == n / 2 ? power : 2.0 * power;
    }
    const double meanSquare = total / (static_cast<double>(n) * windowPower);
    return meanSquare > 0.0 ? 10.0 * std::log10(meanSquare) : kSilentDb;
}

} // namespace keel::testing
