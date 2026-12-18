#pragma once

#include <concepts>

// The static curve of a downward compressor: how many decibels of gain reduction a steady level
// receives. Design, measurements and limits: docs/DYNAMICS.md section 3.
//
// The curve is the quadratic soft knee of D. Giannoulis, M. Massberg and J. D. Reiss, "Digital Dynamic
// Range Compressor Design - A Tutorial and Analysis", J. Audio Eng. Soc. 60(6), 2012, equation (4). For
// a level x, threshold T, ratio R and knee width W (all but R in dB), the output level is
//
//   x                                         where 2 (x - T) <  -W
//   x + (1/R - 1) (x - T + W/2)^2 / (2 W)     where 2 |x - T| <=  W
//   T + (x - T) / R                           where 2 (x - T) >   W
//
// Keel writes it as a reduction in terms of the overshoot d = x - T, the half width h = W / 2 and the
// slope s = 1 - 1/R (0 for no compression, 1 for an infinite ratio):
//
//   r(d) = 0                          for d <= -h
//   r(d) = s (d + h)^2 / (4 h)        for -h < d < h
//   r(d) = s d                        for d >= h
//
// which is the same function (x - y = r). Both edges join with equal value and slope: at d = -h the
// quadratic and its derivative s (d + h) / (2 h) vanish, and at d = h they reach s h and s. A hard
// knee (h = 0) has an empty middle piece, so no division by zero can occur.

namespace keel::dsp {

/// A downward-compression curve: threshold, ratio in [1, +infinity], knee width.
///
/// Threads: any; a trivially copyable value type with no state. Every member is constexpr, allocates
/// nothing and calls no libm, so a realtime owner may rebuild one per control tick.
class GainReductionCurve {
public:
    static constexpr float kMinThresholdDb = -120.0f;
    static constexpr float kMaxThresholdDb = 24.0f;
    static constexpr float kMaxKneeDb = 48.0f;

    /// The reduction r(d) above for an overshoot d = level - threshold in dB, a knee half width
    /// h >= 0 in dB and a slope s = 1 - 1/ratio in [0, 1]. Exposed so that a processor ramping h and s
    /// sample by sample evaluates exactly this function; any (h, s) pair gives a curve that is
    /// continuous in d.
    template <std::floating_point T>
    [[nodiscard]] static constexpr T reduction(T overshootDb, T halfKneeDb, T slope) noexcept {
        if (overshootDb <= -halfKneeDb) {
            return T{0};
        }
        // The middle piece needs h > 0, which the two tests imply; the second says so explicitly, so a
        // compiler that propagates h = 0 sees no division by zero.
        if (overshootDb >= halfKneeDb || !(halfKneeDb > T{0})) {
            return slope * overshootDb;
        }
        const T rise = overshootDb + halfKneeDb;
        return slope * rise * rise / (T{4} * halfKneeDb);
    }

    /// 1 - 1/ratio with the ratio clamped to [1, +infinity] (NaN counts as 1).
    [[nodiscard]] static constexpr float slopeForRatio(float ratio) noexcept {
        const float clamped = ratio >= 1.0f ? ratio : 1.0f;
        return 1.0f - 1.0f / clamped;
    }

    /// Unity: no reduction at any level (threshold 0 dB, ratio 1, hard knee).
    constexpr GainReductionCurve() noexcept = default;

    /// Threshold clamped to [kMinThresholdDb, kMaxThresholdDb], ratio to [1, +infinity], knee width
    /// to [0, kMaxKneeDb]; NaN lands on the lower bound.
    constexpr GainReductionCurve(float thresholdDb, float ratio, float kneeDb) noexcept
        : threshold_(clampOrLow(thresholdDb, kMinThresholdDb, kMaxThresholdDb)),
          ratio_(ratio >= 1.0f ? ratio : 1.0f), knee_(clampOrLow(kneeDb, 0.0f, kMaxKneeDb)),
          slope_(slopeForRatio(ratio)) {}

    /// Gain reduction in dB (>= 0) for a steady level in dB.
    [[nodiscard]] constexpr float reductionDb(float levelDb) const noexcept {
        return reduction(levelDb - threshold_, 0.5f * knee_, slope_);
    }

    /// The output level in dB for a steady level in dB: levelDb - reductionDb(levelDb).
    [[nodiscard]] constexpr float outputDb(float levelDb) const noexcept {
        return levelDb - reductionDb(levelDb);
    }

    [[nodiscard]] constexpr float thresholdDb() const noexcept { return threshold_; }
    [[nodiscard]] constexpr float ratio() const noexcept { return ratio_; }
    [[nodiscard]] constexpr float kneeDb() const noexcept { return knee_; }
    /// 1 - 1/ratio: the reduction per dB of overshoot above the knee.
    [[nodiscard]] constexpr float slope() const noexcept { return slope_; }

private:
    [[nodiscard]] static constexpr float clampOrLow(float value, float low, float high) noexcept {
        const float raised = value > low ? value : low;
        return raised < high ? raised : high;
    }

    float threshold_ = 0.0f;
    float ratio_ = 1.0f;
    float knee_ = 0.0f;
    float slope_ = 0.0f;
};

} // namespace keel::dsp
