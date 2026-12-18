#pragma once

// The spectral operations spectral::VoiceShifter is built on (keel/spectral/voice_shifter.hpp): the
// length constants, the formant envelope path, and shiftByRatio with the peak location and the
// fractional relocation it runs on. Promoted with the shifter from Spectral Scrambler's engine
// (products/spectralscrambler/engine/include/spectralscrambler/engine/spectral_ops.hpp at 5479559d),
// which keeps the rest of its operations. Only what the shifter calls came across, and every body
// is the product's token for token, except that its std::fill calls are plain loops: under the fuzz
// preset's instrumentation the effect analysis cannot see through std::fill, and these run inside
// KEEL_RT functions (docs/CLAUDE_ARCHITECT_BRIEF.md §11). The shifter's output is sample-identical to
// the product's copy (docs/SPECTRAL.md §8), and a change here needs that comparison run again.
//
// Allocation-free: everything works on caller-provided arrays, so all of it is safe on the audio
// thread. Spectra are separate re and im arrays, bin 0 (DC) to bin N / 2 (Nyquist). The functions
// that depend on the analysis length take a trailing bin count `nb` that defaults to kNumBins; fixed
// scratch inside them is sized for kNumBins and only its first `nb` entries are used, so a short
// frame costs no more stack, only less work. Two invariants hold at either length:
//   * the hop is always a quarter of the length, so a bin's per-frame advance is a quarter turn
//     (90 degrees) at any size and the phase arithmetic below does not change;
//   * a Hann window at 75 % overlap sums its squares to 1.5 at any length, so the overlap-add
//     divisor does not change either.

#include <algorithm>
#include <cmath>
#include <numbers>

namespace keel::spectral::detail::shifter {

inline constexpr int kFftOrder = 11;
inline constexpr int kFftSize = 1 << kFftOrder;   // 2048
inline constexpr int kHop = kFftSize / 4;         // 512: 75 % overlap
inline constexpr int kNumBins = kFftSize / 2 + 1; // 1025
inline constexpr int kEnvBands = 24;
inline constexpr int kMinFftOrder = kFftOrder - 1; // 1024

inline constexpr float kPi = std::numbers::pi_v<float>;
inline constexpr float kTwoPi = 2.0f * std::numbers::pi_v<float>;
inline constexpr float kHalfPi = 0.5f * std::numbers::pi_v<float>;

//==================================================================================================
// Basics

/// The first bin the shift may move: everything below ~32 Hz stays put (no DC thumps).
[[nodiscard]] inline int lowBinFor(double sampleRate, int n = kFftSize) noexcept {
    return std::max(1, static_cast<int>(std::ceil(32.0 * n / sampleRate)));
}

inline void fillHann(float* w, int n = kFftSize) noexcept {
    for (int i = 0; i < n; ++i) {
        w[i] = 0.5f - 0.5f * std::cos(kTwoPi * static_cast<float>(i) / static_cast<float>(n));
    }
}

inline void fillEnvBands(int* bandOfBin, int lowBin, int nb = kNumBins) noexcept {
    for (int b = 0; b < lowBin; ++b) {
        bandOfBin[b] = 0;
    }
    for (int b = lowBin; b < nb; ++b) {
        const double u = std::log(static_cast<double>(b) / lowBin) / std::log(static_cast<double>(nb) / lowBin);
        bandOfBin[b] = std::clamp(static_cast<int>(u * kEnvBands), 0, kEnvBands - 1);
    }
}

//==================================================================================================
// The envelope

struct EnvScratch {
    float ref[kEnvBands];
    float cur[kEnvBands];
    float gain[kEnvBands];
    float smooth[kEnvBands];
    int count[kEnvBands];
};

inline void smoothBands(EnvScratch& s) noexcept {
    for (int band = 0; band < kEnvBands; ++band) {
        const float prev = s.gain[std::max(0, band - 1)];
        const float next = s.gain[std::min(kEnvBands - 1, band + 1)];
        s.smooth[band] = 0.25f * prev + 0.5f * s.gain[band] + 0.25f * next;
    }
}

/// Pulls the 24-band envelope of (re, im) toward the envelope of refMag by `amount` (0..1).
inline void matchEnvelope(float* re, float* im, const float* refMag, float amount, const int* bandOfBin, int lowBin,
                          EnvScratch& s, int nb = kNumBins) noexcept {
    if (amount <= 0.001f) {
        return;
    }
    for (int band = 0; band < kEnvBands; ++band) {
        s.ref[band] = 0.0f;
        s.cur[band] = 0.0f;
        s.count[band] = 0;
    }
    for (int b = lowBin; b < nb; ++b) {
        const int band = bandOfBin[b];
        s.ref[band] += refMag[b];
        s.cur[band] += std::sqrt(re[b] * re[b] + im[b] * im[b]);
        s.count[band]++;
    }
    for (int band = 0; band < kEnvBands; ++band) {
        const float eps = 1.0e-6f * static_cast<float>(std::max(1, s.count[band]));
        const float g = (s.ref[band] + eps) / (s.cur[band] + eps);
        s.gain[band] = 1.0f + (std::clamp(g, 0.0625f, 16.0f) - 1.0f) * amount;
    }
    smoothBands(s);
    for (int b = lowBin; b < nb; ++b) {
        const float g = s.smooth[bandOfBin[b]];
        re[b] *= g;
        im[b] *= g;
    }
}

//==================================================================================================
// Peaks

/// Parabolic peak refinement on LOG magnitude. On linear magnitude the parabola is biased by up to
/// 0.05 bin for a Hann lobe; on log magnitude the bias is under 0.02 bin. `p` must have both
/// neighbours.
[[nodiscard]] inline double refinePeak(const float* mag, int p) noexcept {
    const float l0 = std::log(mag[p - 1] + 1.0e-12f);
    const float l1 = std::log(mag[p] + 1.0e-12f);
    const float l2 = std::log(mag[p + 1] + 1.0e-12f);
    const float denom = l0 - 2.0f * l1 + l2;
    const float delta = (std::abs(denom) > 1.0e-12f) ? std::clamp(0.5f * (l0 - l2) / denom, -0.5f, 0.5f) : 0.0f;
    return static_cast<double>(p) + static_cast<double>(delta);
}

/// Wraps to [-pi, pi). Multiply-floor rather than fmod: the same result, cheaper.
[[nodiscard]] inline float princarg(float x) noexcept {
    return x - kTwoPi * std::floor((x + kPi) / kTwoPi);
}

/// The bin of the partial that bin b belongs to: a hill-climb of at most 3 steps to the nearest LOCAL
/// maximum. Taking the strongest bin within a window instead hands a bin to a louder neighbouring
/// partial closer than the window (any pitched source below ~130 Hz, any close chord), and refining on
/// a skirt edge yields a position that belongs to nothing.
[[nodiscard]] inline int climbToLocalMax(const float* mag, int b, int lowBin, int nb = kNumBins) noexcept {
    int c = std::clamp(b, lowBin, nb - 1);
    for (int step = 0; step < 3; ++step) {
        const float here = mag[c];
        const float left = (c - 1 >= lowBin) ? mag[c - 1] : -1.0f;
        const float right = (c + 1 <= nb - 1) ? mag[c + 1] : -1.0f;
        if (left > here && left >= right) {
            --c;
        } else if (right > here) {
            ++c;
        } else {
            break;
        }
    }
    return c;
}

[[nodiscard]] inline double refineIfPeak(const float* mag, int c, int nb = kNumBins) noexcept {
    if (c <= 0 || c >= nb - 1 || mag[c] < mag[c - 1] || mag[c] < mag[c + 1]) {
        return static_cast<double>(c);
    }
    return refinePeak(mag, c);
}

/// peakPos[b] = the refined position of the partial bin b belongs to, for every bin at or above
/// lowBin. Every bin of one lobe climbs to the same local maximum, so each maximum is refined once
/// instead of once per bin: the parabola costs three logarithms, and running it per bin was the most
/// expensive thing in the shifter.
inline void fillPeakPositions(const float* mag, int lowBin, float* peakPos, int nb = kNumBins) noexcept {
    float refined[kNumBins];
    for (int b = 0; b < nb; ++b) {
        refined[b] = -1.0e30f;
    }
    for (int b = lowBin; b < nb; ++b) {
        const int c = climbToLocalMax(mag, b, lowBin, nb);
        if (refined[c] < -1.0e29f) {
            refined[c] = static_cast<float>(refineIfPeak(mag, c, nb));
        }
        peakPos[b] = refined[c];
    }
}

//==================================================================================================
// Relocation

/// Fractional relocation: the content at bin b moves by shift[b] bins, any real value. Three things
/// make the result one clean tone at exactly the new frequency.
///  * The lobe is resampled onto the eight bins around b + shift. A windowed sinusoid at a fractional
///    position has an alternating-sign lobe (the window is centred at N / 2); de-alternating with
///    (-1)^k leaves the smooth spectrum of the centred frame, which is band-limited to the frame length
///    and therefore EXACTLY reconstructed between its bin samples by sinc interpolation (linear or
///    cubic taps misread a Hann lobe, sampled at only 3-4 points, by ~0.2 bin). Folding the
///    re-alternation (-1)^j into the kernel gives tap j = sin(pi fr) / (pi (fr - j)), times a phase of
///    pi * fr. The magnitude lobe then really sits at the fractional position and the overlap-add has
///    no level dip and no images. An integer shift is a single exact tap.
///  * The frequency change is carried by an accumulated phase, rotPhase += shift quarter turns per
///    frame (hop = N / 4). It must be an accumulator, not "shift * frameIndex": when the shift changes
///    from frame to frame the product form's error is that change times the absolute frame index.
///  * Bins that move as one partial share ONE accumulator. `leader[b]` names the bin whose accumulator
///    bin b follows (itself when it moves on its own; nullptr = every bin on its own). Members are kept
///    synced to their leader, so a leader change (a peak crossing a bin boundary) is seamless.
/// Bins below lowBin pass through. Accumulates into out, which the caller zeroes.
inline void relocateFractionalCore(const float* re, const float* im, int stride, const float* shift,
                                   const int* leader, int lowBin, float* rotPhase, float* outRe, float* outIm,
                                   int nb = kNumBins) noexcept {
    for (int b = 0; b < lowBin; ++b) {
        outRe[b] += re[b * stride];
        outIm[b] += im[b * stride];
    }
    // Pass 1: advance every accumulator that is used on its own behalf.
    for (int b = lowBin; b < nb; ++b) {
        const float sh = shift[b];
        if (std::abs(sh) < 1.0e-9f || (leader != nullptr && leader[b] != b)) {
            continue;
        }
        rotPhase[b] = princarg(rotPhase[b] + sh * kHalfPi);
    }
    // Pass 2: place. Bins far below the loudest one in the frame contribute nothing audible but each
    // still costs eight sinc taps, so the floor is found first (one cheap pass).
    float peakSq = 0.0f;
    for (int b = lowBin; b < nb; ++b) {
        const float r = re[b * stride];
        const float i = im[b * stride];
        peakSq = std::max(peakSq, r * r + i * i);
    }
    const float floorSq = peakSq * 1.0e-10f; // -100 dB, well under any noise floor

    float cachedSh = 0.0f;
    float cachedPh = 0.0f;
    float cachedCos = 1.0f;
    float cachedSin = 0.0f;
    float cachedW[8] = {}; // the eight sinc tap weights, which depend only on fr
    bool haveTrig = false;
    for (int b = lowBin; b < nb; ++b) {
        const float r = re[b * stride];
        const float i = im[b * stride];
        const float sh = shift[b];
        if (std::abs(sh) < 1.0e-9f) {
            outRe[b] += r;
            outIm[b] += i;
            continue;
        }
        float ph = rotPhase[b];
        if (leader != nullptr && leader[b] != b) {
            ph = rotPhase[leader[b]];
            rotPhase[b] = ph;
        }
        // Skipped AFTER the phase bookkeeping above, never before: the accumulators must stay
        // correct for when this bin becomes audible again.
        if (r * r + i * i < floorSq) {
            continue;
        }

        const double p = static_cast<double>(b) + static_cast<double>(sh);
        const int t0 = static_cast<int>(std::floor(p));
        const auto fr = static_cast<float>(p - static_cast<double>(t0));
        // b is an integer, so fr depends only on sh: every bin of one lobe shares a shift AND
        // (through `leader`) a phase, which makes all three of these identical across the lobe.
        if (!haveTrig || sh != cachedSh || ph != cachedPh) {
            const float ang = ph + kPi * fr;
            cachedCos = std::cos(ang);
            cachedSin = std::sin(ang);
            const float sp = std::sin(kPi * fr);
            for (int j = -3; j <= 4; ++j) {
                cachedW[j + 3] = sp / (kPi * (fr - static_cast<float>(j)));
            }
            cachedSh = sh;
            cachedPh = ph;
            haveTrig = true;
        }
        const float c = cachedCos;
        const float s = cachedSin;
        const float xr = r * c - i * s;
        const float xi = r * s + i * c;
        if (fr < 1.0e-6f) {
            if (t0 >= lowBin && t0 <= nb - 1) {
                outRe[t0] += xr;
                outIm[t0] += xi;
            }
            continue;
        }
        // Sinc taps with the re-alternation folded in: tap j = sin(pi fr) / (pi (fr - j)). fr -> 1 gives
        // -1 at t0 + 1, which with the pi * fr phase equals the fr = 0 tap there: continuous across
        // bin boundaries.
        const int jLo = std::max(-3, lowBin - t0);
        const int jHi = std::min(4, nb - 1 - t0);
        for (int j = jLo; j <= jHi; ++j) {
            const float wt = cachedW[j + 3];
            outRe[t0 + j] += wt * xr;
            outIm[t0 + j] += wt * xi;
        }
    }
}

/// Shifts a spectrum by a frequency ratio, peak-locked: every bin moves by the exact fractional shift
/// of the partial it belongs to, so a retuned partial is one clean tone at the target frequency. `mag`
/// locates the partials. `rotPhase` is this channel's accumulator. The output arrays are overwritten.
inline void shiftByRatio(const float* re, const float* im, const float* mag, double ratio, int lowBin,
                         float* rotPhase, float* outRe, float* outIm, int nb = kNumBins) noexcept {
    float shift[kNumBins];
    int leader[kNumBins];
    for (int b = 0; b < lowBin; ++b) {
        shift[b] = 0.0f;
        leader[b] = b;
    }
    float peakPos[kNumBins];
    fillPeakPositions(mag, lowBin, peakPos, nb);
    for (int b = lowBin; b < nb; ++b) {
        const auto pk = static_cast<double>(peakPos[b]);
        leader[b] = std::clamp(static_cast<int>(std::lround(pk)), lowBin, nb - 1);
        shift[b] = static_cast<float>(pk * (ratio - 1.0));
    }
    for (int b = 0; b < nb; ++b) {
        outRe[b] = 0.0f;
        outIm[b] = 0.0f;
    }
    relocateFractionalCore(re, im, 1, shift, leader, lowBin, rotPhase, outRe, outIm, nb);
}

} // namespace keel::spectral::detail::shifter
