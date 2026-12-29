#pragma once

#include <keel/testing/measure/fft.hpp>
#include <keel/testing/measure/windows.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <vector>

// The click of a one-off switch (the DSP roadmap's E2; docs/TESTING.md "Measurement kit"): a discrete control - a
// filter type, an oscillator source - changing at one frame. Designed with the DSP library on 2026-10-06 and corrected
// by an experiment the same day: fitting the declared partials on each side of the switch and subtracting each side's
// fit from its own side rebuilds the instant step, so that residual read 0.0 dB on every instant switch and +93 to
// +97 dB on clean 1 to 5 ms fades - blind, and backwards. What is measured instead:
//
//   * the render's energy FAR from the declared partials - beyond each one's main lobe (4 window bins) plus a clean
//     transition's own spread (200 Hz, a 5 ms fade), and beyond 0 Hz's - in a 10 ms Blackman-Harris window. The window
//     slides from the switch frame to `settleSeconds` after it, where the transition may still be, and the largest is
//     taken;
//   * its EXCESS over the largest of the same statistic in four windows away from it, two before and two after;
//   * judged three ways: C = excess / the carrier (the larger side's partials, as fitted, in the window), the level,
//     against DL-009's -60 dB; M = excess / the window's far energy, its visibility against what the render holds
//     there anyway, against -20 dB; and A = excess / the CHANGE's energy (the after-fit less the before-fit, windowed
//     the same way), its ABRUPTNESS, which is what tells a click from a large clean change. C alone cannot: it scales
//     with how much changed - an instant switch that changes the partials by a ten-thousandth reads C -97.7 dB and
//     A -17.7 dB, the A of a full change - so a small abrupt change and a large smooth one can read the same C. The
//     switch FAILS only when all three are at or above their thresholds.
//   * The fits are least squares at the declared frequencies with a DC term (so a DC step counts in the change) over
//     `contextSeconds` each side, the transition excluded.
//   * A's threshold is CALIBRATED, never assumed (OR-001's rule), per sample rate and per declared partial set:
//     calibratedSwitchThresholdDb() synthesises clean switches between random states - each partial's gain from 0.1 to
//     1 and its phase at random on either side - and returns the largest A plus 1 dB. CLEAN means complete in 5 ms or
//     more, per sample, by Keel's own conventions: a raised cosine and a linear ramp of 5 ms, and a one-pole reaching
//     99 % in 5 ms (dsp::ExpSmoother's convention, which the DSP library pointed out; at 95 % the one-pole would have
//     set a threshold that Keel's own smoother fails). Longer transitions of each shape measure lower.
//   * A crossfade STEPPED once per control tick is not clean however long it is - a train of small steps, -31 dB at
//     worst for a 5 ms raised cosine held 32 frames at a time, which instant switches overlap - and the report names
//     it: `stepped` when three or more successive tick boundaries carry a step in the render above fs / 4.

namespace keel::testing::measure {

/// What the switch measure reads and what it fails. The defaults are the DSP library's design of 2026-10-06.
struct SwitchOptions {
    double sampleRate = 48000.0;
    double windowSeconds = 0.010;
    double contextSeconds = 0.050; ///< each side of the transition: the span the partials are fitted on
    double settleSeconds = 0.020;  ///< how long after the switch frame the transition may still be going on
    std::size_t zeroPad = 16;      ///< the FFT is at least this many times the window
    double mainLobeBins = 4.0;     ///< the window's main lobe, half its width, in window bins
    double spreadHz = 200.0;       ///< a clean transition's own spread around each partial: 1 / 5 ms
    double failCDb = -60.0;        ///< the excess against the carrier ...
    double failMDb = -20.0;        ///< ... against the window's own far energy ...
    double periodFrames = 32.0;    ///< the control tick, for `stepped`
    std::size_t tickPhase = 0;     ///< the frame of the render a tick falls on, modulo the period
};

/// What one switch did.
struct SwitchReport {
    bool applicable = false;       ///< the render is long enough around the switch and some partial is declared
    double cDb = -300.0;           ///< the far excess against the carrier
    double mDb = -300.0;           ///< against the switch window's far energy
    double aDb = -300.0;           ///< against the change's energy: the transition's abruptness
    double changeDb = -300.0;      ///< the change against the carrier: how much the switch changed
    double thresholdADb = 0.0;     ///< the threshold A was judged against
    std::size_t windowCentre = 0;  ///< the frame the worst switch window was centred on
    std::size_t steps = 0;         ///< successive tick boundaries carrying a step, the longest run
    bool stepped = false;          ///< three or more: a crossfade stepped once per tick
    bool fails = false;            ///< C, M and A all at or above their thresholds
};

namespace detail {

/// Least squares by Householder QR: `a` is rows x cols, column-major, overwritten. A column with no independent
/// content left gets a zero coefficient.
[[nodiscard]] inline std::vector<double> leastSquares(std::vector<double> a, std::size_t rows, std::size_t cols,
                                                      std::vector<double> b) {
    std::vector<double> x(cols, 0.0);
    if (rows < cols || a.size() != rows * cols || b.size() != rows) {
        return x;
    }
    std::vector<double> diagonal(cols, 0.0);
    for (std::size_t j = 0; j < cols; ++j) {
        double* column = a.data() + j * rows;
        double norm = 0.0;
        for (std::size_t i = j; i < rows; ++i) {
            norm += column[i] * column[i];
        }
        norm = std::sqrt(norm);
        if (!(norm > 0.0)) {
            continue;
        }
        const double alpha = column[j] > 0.0 ? -norm : norm;
        column[j] -= alpha; // v = x - alpha e1, kept in place
        double vv = 0.0;
        for (std::size_t i = j; i < rows; ++i) {
            vv += column[i] * column[i];
        }
        diagonal[j] = alpha;
        if (!(vv > 0.0)) {
            continue;
        }
        for (std::size_t k = j + 1; k < cols; ++k) {
            double* other = a.data() + k * rows;
            double dot = 0.0;
            for (std::size_t i = j; i < rows; ++i) {
                dot += column[i] * other[i];
            }
            const double scale = 2.0 * dot / vv;
            for (std::size_t i = j; i < rows; ++i) {
                other[i] -= scale * column[i];
            }
        }
        double dot = 0.0;
        for (std::size_t i = j; i < rows; ++i) {
            dot += column[i] * b[i];
        }
        const double scale = 2.0 * dot / vv;
        for (std::size_t i = j; i < rows; ++i) {
            b[i] -= scale * column[i];
        }
    }
    double largest = 0.0;
    for (const double d : diagonal) {
        largest = std::max(largest, std::abs(d));
    }
    for (std::size_t j = cols; j-- > 0;) {
        if (!(std::abs(diagonal[j]) > largest * 1e-12)) {
            x[j] = 0.0;
            continue;
        }
        double sum = b[j];
        for (std::size_t k = j + 1; k < cols; ++k) {
            sum -= a[k * rows + j] * x[k];
        }
        x[j] = sum / diagonal[j];
    }
    return x;
}

/// The declared partials the fits can use: inside (0, fs / 2), and one of any two closer than `mergeHz`.
[[nodiscard]] inline std::vector<double> fittablePartials(std::span<const double> partialHz, double nyquist, double mergeHz) {
    std::vector<double> sorted;
    for (const double hz : partialHz) {
        if (hz > 0.0 && hz < nyquist) {
            sorted.push_back(hz);
        }
    }
    std::sort(sorted.begin(), sorted.end());
    std::vector<double> kept;
    for (const double hz : sorted) {
        if (kept.empty() || hz - kept.back() >= mergeHz) {
            kept.push_back(hz);
        }
    }
    return kept;
}

/// The fitted model of the span [begin, end): a cosine and a sine per partial, and a constant.
[[nodiscard]] inline std::vector<double> fitPartials(std::span<const float> render, std::size_t begin, std::size_t end,
                                                     std::span<const double> partialHz, double sampleRate) {
    const std::size_t rows = end - begin;
    const std::size_t cols = 2 * partialHz.size() + 1;
    std::vector<double> a(rows * cols);
    std::vector<double> b(rows);
    for (std::size_t i = 0; i < rows; ++i) {
        const double t = static_cast<double>(begin + i);
        for (std::size_t p = 0; p < partialHz.size(); ++p) {
            const double phase = 2.0 * std::numbers::pi * partialHz[p] * t / sampleRate;
            a[(2 * p) * rows + i] = std::cos(phase);
            a[(2 * p + 1) * rows + i] = std::sin(phase);
        }
        a[(cols - 1) * rows + i] = 1.0;
        b[i] = static_cast<double>(render[begin + i]);
    }
    return leastSquares(std::move(a), rows, cols, std::move(b));
}

/// The fitted model evaluated at frame `frame`.
[[nodiscard]] inline double evaluatePartials(std::span<const double> coefficients, std::span<const double> partialHz,
                                             double sampleRate, std::size_t frame) {
    double sum = coefficients.empty() ? 0.0 : coefficients.back();
    const double t = static_cast<double>(frame);
    for (std::size_t p = 0; p < partialHz.size(); ++p) {
        const double phase = 2.0 * std::numbers::pi * partialHz[p] * t / sampleRate;
        sum += coefficients[2 * p] * std::cos(phase) + coefficients[2 * p + 1] * std::sin(phase);
    }
    return sum;
}

/// The windowed energy of `samples` [begin, begin + window.size()), over the bins `mask` marks (empty: all).
[[nodiscard]] inline double windowEnergy(std::span<const float> samples, std::size_t begin, std::size_t nfft,
                                         std::span<const double> window, std::span<const unsigned char> mask = {}) {
    const std::vector<double> power = powerSpectrum(samples.subspan(begin, window.size()), nfft, window);
    double sum = 0.0;
    for (std::size_t k = 0; k < power.size(); ++k) {
        sum += mask.empty() || mask[k] != 0 ? power[k] : 0.0;
    }
    return sum;
}

/// The longest run of successive tick boundaries - frames tickPhase + k * period - in [begin, end) at which the render
/// holds a step: its content above fs / 4 (a 31-tap Blackman-Harris windowed-sinc high-pass, which leaves the
/// declared partials about 90 dB down) within a quarter period of the boundary is at least ten times what it holds in
/// the half period after, and ten times the largest such burst in [quietBegin, quietEnd), where nothing switches.
[[nodiscard]] inline std::size_t tickSteps(std::span<const float> render, std::size_t begin, std::size_t end,
                                           std::size_t quietBegin, std::size_t quietEnd, double period,
                                           std::size_t tickPhase) {
    constexpr std::size_t kTaps = 31;
    constexpr std::size_t kDelay = kTaps / 2;
    if (!(period >= 4.0) || end > render.size()) {
        return 0;
    }
    const std::vector<double> window = blackmanHarrisWindow(kTaps);
    double taps[kTaps];
    double dc = 0.0;
    for (std::size_t n = 0; n < kTaps; ++n) { // a low-pass at fs / 4 with unit gain at 0 Hz ...
        const double x = static_cast<double>(n) - static_cast<double>(kDelay);
        const double sinc = x == 0.0 ? 1.0 : std::sin(0.5 * std::numbers::pi * x) / (0.5 * std::numbers::pi * x);
        taps[n] = 0.5 * sinc * window[n];
        dc += taps[n];
    }
    for (double& tap : taps) { // ... and the high-pass as a delta less it
        tap = -tap / dc;
    }
    taps[kDelay] += 1.0;
    const auto highPassed = [&](std::size_t t) { // output aligned with the input frame t
        double sum = 0.0;
        for (std::size_t n = 0; n < kTaps; ++n) {
            const std::size_t source = t + kDelay - n;
            sum += source < render.size() ? taps[n] * static_cast<double>(render[source]) : 0.0;
        }
        return sum;
    };
    const auto quarter = static_cast<std::size_t>(std::lround(period / 4.0));
    const auto energyOver = [&](std::size_t from, std::size_t to) {
        double sum = 0.0;
        for (std::size_t t = from; t < to; ++t) {
            const double y = highPassed(t);
            sum += y * y;
        }
        return sum;
    };
    const auto burstAt = [&](std::size_t tick, double& between) {
        between = energyOver(tick + quarter, tick + 3 * quarter);
        return energyOver(tick >= quarter ? tick - quarter : 0, tick + quarter);
    };
    const auto ticksIn = [&](std::size_t from, std::size_t to, auto&& visit) {
        for (std::size_t k = 0;; ++k) {
            const auto tick = static_cast<std::size_t>(std::llround(static_cast<double>(tickPhase) + period * static_cast<double>(k)));
            if (tick >= to) {
                break;
            }
            if (tick >= from && tick + 3 * quarter + kDelay < render.size()) {
                visit(tick);
            }
        }
    };
    double background = 0.0;
    ticksIn(quietBegin, quietEnd, [&](std::size_t tick) {
        double between = 0.0;
        background = std::max(background, burstAt(tick, between));
    });
    std::size_t run = 0;
    std::size_t longest = 0;
    ticksIn(begin, end, [&](std::size_t tick) {
        double between = 0.0;
        const double burst = burstAt(tick, between);
        const bool step = burst > 0.0 && burst >= 10.0 * between && burst >= 10.0 * background;
        run = step ? run + 1 : 0;
        longest = std::max(longest, run);
    });
    return longest;
}

/// A deterministic uniform in [0, 1) (splitmix64, Vigna's public-domain mixer).
[[nodiscard]] inline double uniform01(std::uint64_t& state) noexcept {
    std::uint64_t z = (state += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    z ^= z >> 31;
    return static_cast<double>(z >> 11) * 0x1.0p-53;
}

} // namespace detail

/// Measures the switch at `switchFrame` of `render` (see the top of this file). The render must hold
/// `contextSeconds` before the switch and `settleSeconds` plus `contextSeconds` after it.
[[nodiscard]] inline SwitchReport switchClick(std::span<const float> render, std::size_t switchFrame,
                                              std::span<const double> partialHz, double thresholdADb,
                                              const SwitchOptions& options = {}) {
    SwitchReport report;
    report.thresholdADb = thresholdADb;
    const double fs = options.sampleRate;
    if (!(fs > 0.0)) {
        return report;
    }
    const auto length = static_cast<std::size_t>(std::lround(options.windowSeconds * fs));
    const auto context = static_cast<std::size_t>(std::lround(options.contextSeconds * fs));
    const auto settle = static_cast<std::size_t>(std::lround(options.settleSeconds * fs));
    const std::size_t half = length / 2;
    if (length < 8 || context < 2 * length || switchFrame < context || switchFrame + settle + context > render.size()) {
        return report;
    }
    const std::vector<double> partials = detail::fittablePartials(partialHz, fs / 2.0, 1.0 / options.contextSeconds);
    if (partials.empty()) {
        return report;
    }
    const std::size_t beforeBegin = switchFrame - context;
    const std::size_t beforeEnd = switchFrame - half;
    const std::size_t afterBegin = switchFrame + settle + half;
    const std::size_t afterEnd = switchFrame + settle + context;
    const std::vector<double> before = detail::fitPartials(render, beforeBegin, beforeEnd, partials, fs);
    const std::vector<double> after = detail::fitPartials(render, afterBegin, afterEnd, partials, fs);

    const std::size_t nfft = fftSizeAtLeast(options.zeroPad * length);
    const std::size_t bins = nfft / 2 + 1;
    const double binHz = fs / static_cast<double>(nfft);
    const double guardHz = options.mainLobeBins * fs / static_cast<double>(length) + options.spreadHz;
    std::vector<unsigned char> far(bins, 1);
    for (std::size_t k = 0; k < bins; ++k) {
        const double f = binHz * static_cast<double>(k);
        far[k] = f > guardHz ? 1 : 0;
        for (const double hz : partials) {
            far[k] = std::abs(f - hz) > guardHz ? far[k] : static_cast<unsigned char>(0);
        }
    }
    const std::vector<double> window = blackmanHarrisWindow(length);

    double worst = -1.0;
    std::size_t worstCentre = switchFrame;
    for (std::size_t centre = switchFrame; centre <= switchFrame + settle; centre += std::max<std::size_t>(1, length / 4)) {
        const double energy = detail::windowEnergy(render, centre - half, nfft, window, far);
        if (energy > worst) {
            worst = energy;
            worstCentre = centre;
        }
    }
    double elsewhere = 0.0;
    for (const std::size_t begin : {beforeBegin, (beforeBegin + beforeEnd) / 2 - half, afterBegin, afterEnd - length}) {
        elsewhere = std::max(elsewhere, detail::windowEnergy(render, begin, nfft, window, far));
    }
    const double excess = std::max(worst - elsewhere, 0.0);

    std::vector<float> fittedBefore(length);
    std::vector<float> fittedAfter(length);
    std::vector<float> change(length);
    for (std::size_t i = 0; i < length; ++i) {
        const std::size_t frame = worstCentre - half + i;
        const double b = detail::evaluatePartials(before, partials, fs, frame);
        const double a = detail::evaluatePartials(after, partials, fs, frame);
        fittedBefore[i] = static_cast<float>(b);
        fittedAfter[i] = static_cast<float>(a);
        change[i] = static_cast<float>(a - b);
    }
    const double carrier = std::max(detail::windowEnergy(fittedBefore, 0, nfft, window),
                                    detail::windowEnergy(fittedAfter, 0, nfft, window));
    const double changed = detail::windowEnergy(change, 0, nfft, window);

    report.applicable = true;
    report.windowCentre = worstCentre;
    report.cDb = powerRatioDb(excess, carrier);
    report.mDb = powerRatioDb(excess, worst);
    report.aDb = changed > 0.0 ? powerRatioDb(excess, changed) : (excess > 0.0 ? 300.0 : -300.0);
    report.changeDb = powerRatioDb(changed, carrier);
    report.steps = detail::tickSteps(render, switchFrame >= half ? switchFrame - half : 0, switchFrame + settle + half,
                                     beforeBegin, beforeEnd, options.periodFrames, options.tickPhase);
    report.stepped = report.steps >= 3;
    report.fails = report.cDb >= options.failCDb && report.mDb >= options.failMDb && report.aDb >= thresholdADb;
    return report;
}

/// The transitions the measure is calibrated and tested on.
enum class SwitchShape : std::uint8_t {
    Instant,
    RaisedCosine,        ///< 0.5 - 0.5 cos, per sample
    Linear,              ///< per sample
    OnePole99,           ///< reaching 99 % in the given time (dsp::ExpSmoother's convention), per sample
    SteppedRaisedCosine, ///< the raised cosine held for `periodFrames` at a time, as a per-tick crossfade would be
};

/// A synthetic switch between two random states of the declared partials - each partial's gain from 0.1 to 1 and its
/// phase at random on either side, the transition starting at a random offset of up to two control ticks after the
/// switch frame - rendered to float, long enough for switchClick().
struct SyntheticSwitch {
    std::vector<float> render;
    std::size_t switchFrame = 0;
};

[[nodiscard]] inline SyntheticSwitch syntheticSwitch(std::span<const double> partialHz, SwitchShape shape, double seconds,
                                                     std::uint64_t seed, const SwitchOptions& options = {}) {
    SyntheticSwitch out;
    const double fs = options.sampleRate;
    const auto length = static_cast<std::size_t>(std::lround(options.windowSeconds * fs));
    const auto context = static_cast<std::size_t>(std::lround(options.contextSeconds * fs));
    const auto settle = static_cast<std::size_t>(std::lround(options.settleSeconds * fs));
    out.switchFrame = context + length;
    out.render.assign(out.switchFrame + settle + context + length, 0.0f);
    std::uint64_t state = seed * 0x2545F4914F6CDD1DULL + static_cast<std::uint64_t>(shape) + 1u;
    std::vector<double> gainBefore(partialHz.size());
    std::vector<double> gainAfter(partialHz.size());
    std::vector<double> phaseBefore(partialHz.size());
    std::vector<double> phaseAfter(partialHz.size());
    for (std::size_t p = 0; p < partialHz.size(); ++p) {
        gainBefore[p] = 0.1 * (0.1 + 0.9 * detail::uniform01(state));
        gainAfter[p] = 0.1 * (0.1 + 0.9 * detail::uniform01(state));
        phaseBefore[p] = 2.0 * std::numbers::pi * detail::uniform01(state);
        phaseAfter[p] = 2.0 * std::numbers::pi * detail::uniform01(state);
    }
    const double offset = std::floor(2.0 * options.periodFrames * detail::uniform01(state));
    const double start = static_cast<double>(out.switchFrame) + offset;
    const double frames = seconds * fs;
    const double period = options.periodFrames >= 1.0 ? options.periodFrames : 1.0;
    for (std::size_t t = 0; t < out.render.size(); ++t) {
        double x = static_cast<double>(t) - start;
        if (shape == SwitchShape::SteppedRaisedCosine) { // the value at the tick, held to the next
            const double phase = static_cast<double>(options.tickPhase);
            x = std::floor((static_cast<double>(t) - phase) / period) * period + phase - start;
        }
        double fade = x >= 0.0 ? 1.0 : 0.0;
        if (shape != SwitchShape::Instant && frames > 0.0) {
            const double u = std::clamp(x / frames, 0.0, 1.0);
            switch (shape) {
            case SwitchShape::RaisedCosine:
            case SwitchShape::SteppedRaisedCosine: fade = 0.5 - 0.5 * std::cos(std::numbers::pi * u); break;
            case SwitchShape::Linear: fade = u; break;
            case SwitchShape::OnePole99: fade = x <= 0.0 ? 0.0 : 1.0 - std::exp(-x * std::log(100.0) / frames); break;
            case SwitchShape::Instant: break;
            }
        }
        double sum = 0.0;
        for (std::size_t p = 0; p < partialHz.size(); ++p) {
            const double w = 2.0 * std::numbers::pi * partialHz[p] / fs * static_cast<double>(t);
            sum += (1.0 - fade) * gainBefore[p] * std::cos(w + phaseBefore[p]) + fade * gainAfter[p] * std::cos(w + phaseAfter[p]);
        }
        out.render[t] = static_cast<float>(sum);
    }
    return out;
}

/// A's threshold for these partials at this rate (see the top of this file): the largest A over clean switches - a
/// raised cosine, a linear ramp and a one-pole to 99 %, each over 5 ms, on `seeds` seeds from `firstSeed` - plus
/// `marginDb`. Score anything against it on seeds disjoint from these.
///
/// A switch's A depends on where in the waveforms it lands - how large the difference between the two states is at
/// that instant against its average - and both classes inherit that spread, so their tails approach each other.
/// Measured on 220, 997 and 3163 Hz at 48 kHz over 512 seeds (the numpy oracle, 2026-10-06): the one-pole to 99 % in
/// 5 ms reaches -31.2 dB at most, -31.7 at its 99th percentile; an instant switch -34.4 at least, -29.3 at its 1st
/// percentile. Eight calibration seeds set -32.2 dB and Keel's own 5 ms smoother failed on one scoring seed in eight,
/// hence 128: the threshold lands between the tails, where no clean switch of the 512 fails and 5 instant switches
/// in 512 pass. Those are not small changes (C -27 to -34 dB, the change +0.7 to +5.1 dB against the carrier): they
/// land where the two states' waveforms meet, so the step is only a kink, which on low partials is as gentle as the
/// 5 ms one-pole's own (the DSP library's analysis) - no change-normalised far-energy statistic separates the two.
/// Hence the script, not the statistic: check 9's click part switches each control at least six times at scattered
/// phases and judges it by the worst.
[[nodiscard]] inline double calibratedSwitchThresholdDb(std::span<const double> partialHz, const SwitchOptions& options = {},
                                                        std::uint64_t firstSeed = 0, std::size_t seeds = 128,
                                                        double marginDb = 1.0) {
    double largest = -300.0;
    for (const SwitchShape shape : {SwitchShape::RaisedCosine, SwitchShape::Linear, SwitchShape::OnePole99}) {
        for (std::uint64_t seed = firstSeed; seed < firstSeed + seeds; ++seed) {
            const SyntheticSwitch clean = syntheticSwitch(partialHz, shape, 0.005, seed, options);
            const SwitchReport report = switchClick(clean.render, clean.switchFrame, partialHz, 0.0, options);
            largest = report.applicable ? std::max(largest, report.aDb) : largest;
        }
    }
    return largest + marginDb;
}

} // namespace keel::testing::measure
