#pragma once

#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/dsp/conversions.hpp>
#include <keel/dsp/math.hpp>

#include <cstdint>
#include <limits>

// Signal level with attack and release ballistics, in decibels. Design, measurements and limits:
// docs/DYNAMICS.md section 4.
//
// Two stages. power() measures: the instantaneous power x^2 (Peak) or its exponential mean with time
// constant rmsSeconds (Rms). follow() applies the ballistics to any decibel signal: a one-pole
// smoother whose coefficient branches on the direction of the step, attack while the target is above
// the followed value and release otherwise (the smooth branching detector of Giannoulis, Massberg and
// Reiss, JAES 2012, equation 17). tick() chains them for a level meter. A compressor instead follows
// its gain reduction (dsp::LinkedCompressor): Giannoulis et al. show that smoothing in the log domain
// after the static curve keeps the attack and release times independent of the level and of how far
// below the threshold the signal came from.
//
// Time convention: attackSeconds, releaseSeconds and rmsSeconds are time constants, the time in which
// a step is 63.2 % (1 - 1/e) complete. The per-sample step fraction is 1 - exp(-1 / (seconds * rate)),
// exact at every sample rate. This differs from Keel's parameter smoothers, whose times are 99 %
// times (docs/DSP_DESIGN.md section 1, D-026); dynamics processors conventionally quote time constants.

namespace keel::dsp {

namespace detail {

/// 1 - e^-u for u >= 0 without libm: a 20-term Horner series of the fractional part times e^-floor(u)
/// by repeated multiplication. Relative error below 1e-14 against std::expm1 (measured in
/// level_detector_test.cpp). 0 for u <= 0 or NaN, 1 from u >= 40, where e^-u is below rounding.
[[nodiscard]] constexpr double oneMinusExpNegative(double u) noexcept {
    if (!(u > 0.0)) {
        return 0.0;
    }
    if (u >= 40.0) {
        return 1.0;
    }
    const auto whole = static_cast<int>(u);
    const double fraction = u - static_cast<double>(whole);
    double partial = 0.0; // 1 - e^-fraction = f (1 - f/2 (1 - f/3 (1 - ...)))
    for (int k = 20; k >= 1; --k) {
        partial = fraction / static_cast<double>(k) * (1.0 - partial);
    }
    if (whole == 0) {
        return partial;
    }
    constexpr double kInverseE = 0.36787944117144233;
    double decay = 1.0 - partial;
    for (int k = 0; k < whole; ++k) {
        decay *= kInverseE;
    }
    return 1.0 - decay;
}

/// e^x without libm, by the series and decomposition of oneMinusExpNegative: e^-|x| as (1 - the series of
/// the fraction) times e^-1 per whole unit, inverted for positive x. |x| is clamped to 40 (NaN counts as
/// 0). Relative error below 1e-14 for |x| <= 10 (measured in level_detector_test.cpp).
[[nodiscard]] constexpr double exponential(double x) noexcept {
    const double magnitude = x < 0.0 ? -x : (x > 0.0 ? x : 0.0);
    const double u = magnitude < 40.0 ? magnitude : 40.0;
    const auto whole = static_cast<int>(u);
    const double fraction = u - static_cast<double>(whole);
    double partial = 0.0;
    for (int k = 20; k >= 1; --k) {
        partial = fraction / static_cast<double>(k) * (1.0 - partial);
    }
    constexpr double kInverseE = 0.36787944117144233;
    double decay = 1.0 - partial;
    for (int k = 0; k < whole; ++k) {
        decay *= kInverseE;
    }
    return x < 0.0 ? decay : 1.0 / decay;
}

/// The per-sample step fraction of a one-pole smoother with time constant `seconds` at `sampleRate`:
/// 1 - exp(-1 / (seconds * sampleRate)). Zero, negative or NaN seconds give 1 (follow at once).
[[nodiscard]] constexpr double ballisticStep(double seconds, double sampleRate) noexcept {
    const double samples = seconds * sampleRate;
    return samples > 0.0 ? oneMinusExpNegative(1.0 / samples) : 1.0;
}

} // namespace detail

enum class LevelDetection : std::uint8_t {
    Peak, ///< the instantaneous power x^2
    Rms,  ///< the exponential mean of x^2 with time constant rmsSeconds
};

/// Ballistics of a LevelDetector. setSettings() clamps every time to its range (NaN to the lower bound).
struct LevelDetectorSettings {
    LevelDetection detection = LevelDetection::Peak;
    float attackSeconds = 0.001f;  ///< time constant of rises, 0 (at once) to 10 s
    float releaseSeconds = 0.100f; ///< time constant of falls, 0 (at once) to 60 s
    float rmsSeconds = 0.030f;     ///< time constant of the mean square, 0.1 ms to 10 s
};

struct LevelDetectorConfig {
    double sampleRate = 48000.0; ///< 8 kHz to 768 kHz
};

/// One channel of level detection: measurement (Peak or Rms) and branching ballistics in decibels.
///
/// Threads: Control calls prepare(); one Realtime owner calls the rest. A trivially copyable value
/// with no owned memory: nothing allocates, locks or calls libm (setSettings() computes its step
/// fractions with detail::oneMinusExpNegative).
/// State: the mean square and the followed value, both double, so that a one-pole step of 2e-5 per
/// sample (a 1 s time constant at 48 kHz) neither stalls nor drifts in rounding. Denormals: the
/// caller's rt::DenormalGuard (docs/DSP_DESIGN.md section 1).
/// Input: magnitudes above kInputLimit count as kInputLimit, and a non-finite sample counts as zero,
/// so neither can poison the recursive state. Power at or below 1e-18 (amplitude 1e-9) reads kFloorDb.
/// Determinism: per-sample state, so results never depend on how a signal is split into calls.
class LevelDetector {
public:
    using Settings = LevelDetectorSettings;
    using Config = LevelDetectorConfig;

    static constexpr double kMinSampleRate = 8000.0;
    static constexpr double kMaxSampleRate = 768000.0;
    static constexpr float kMaxAttackSeconds = 10.0f;
    static constexpr float kMaxReleaseSeconds = 60.0f;
    static constexpr float kMinRmsSeconds = 1.0e-4f;
    static constexpr float kMaxRmsSeconds = 10.0f;
    static constexpr float kFloorDb = kDbFloor;
    static constexpr double kFloorPower = 1.0e-18;
    static constexpr float kInputLimit = 1.0e6f;

    /// Validates the rate, computes the step fractions for the current settings and resets (the
    /// followed value to kFloorDb). Failure (InvalidArgument) keeps everything. Allocates nothing.
    [[nodiscard]] base::Status prepare(const base::NonRealtime& nrt, const Config& config) noexcept;

    /// Stores clamped settings and recomputes the step fractions; the state is kept, so a change of
    /// time constant changes only the speed of what follows. Precondition: prepared (ignored otherwise).
    void setSettings(const Settings& settings) noexcept KEEL_RT;

    // The inline members below are Realtime but carry no KEEL_RT: Clang infers their effects and checks
    // them from every KEEL_RT caller (docs/CODING_STANDARD.md, RS-7).

    /// Clears the mean square and sets the followed value (kFloorDb for a level, 0 for a gain reduction).
    void reset(double followed = static_cast<double>(kFloorDb)) noexcept {
        meanSquare_ = 0.0;
        followed_ = followed;
    }

    /// Measurement stage: advances the mean square by one sample (in both modes, so a change of mode
    /// finds it settled) and returns x^2 (Peak) or the mean square (Rms).
    [[nodiscard]] double power(float x) noexcept {
        const float magnitude = x < 0.0f ? -x : x;
        // NaN fails both comparisons and infinity the second: both count as silence.
        const float limited =
            magnitude <= kInputLimit ? magnitude : (magnitude <= std::numeric_limits<float>::max() ? kInputLimit : 0.0f);
        const double instant = static_cast<double>(limited) * static_cast<double>(limited);
        meanSquare_ += average_ * (instant - meanSquare_);
        return detection_ == LevelDetection::Peak ? instant : meanSquare_;
    }

    /// Ballistics stage: moves the followed value toward `target` by the attack fraction when the
    /// target is above it and by the release fraction otherwise, and returns it.
    [[nodiscard]] double follow(double target) noexcept {
        const double step = target > followed_ ? attack_ : release_;
        followed_ += step * (target - followed_);
        return followed_;
    }

    /// Both stages: the level of one sample in dB after the ballistics.
    [[nodiscard]] float tick(float x) noexcept { return static_cast<float>(follow(static_cast<double>(powerToDb(power(x))))); }

    /// 10 log10(power) through dsp::fastLog2 (docs/DYNAMICS.md section 4 measures the error), with
    /// kFloorDb at or below kFloorPower. Precondition: power finite and at most 1e12.
    [[nodiscard]] static float powerToDb(double power) noexcept {
        return power > kFloorPower ? 0.5f * kPow2ToDb * fastLog2(static_cast<float>(power)) : kFloorDb;
    }

    [[nodiscard]] bool prepared() const noexcept { return sampleRate_ > 0.0; }
    [[nodiscard]] double sampleRate() const noexcept { return sampleRate_; }
    [[nodiscard]] const Settings& settings() const noexcept { return settings_; }
    [[nodiscard]] double followed() const noexcept { return followed_; }
    [[nodiscard]] double meanSquare() const noexcept { return meanSquare_; }
    /// Per-sample step fractions in use (1 follows at once).
    [[nodiscard]] double attackStep() const noexcept { return attack_; }
    [[nodiscard]] double releaseStep() const noexcept { return release_; }
    [[nodiscard]] double averageStep() const noexcept { return average_; }

private:
    Settings settings_{};
    double sampleRate_ = 0.0;
    double attack_ = 1.0;
    double release_ = 1.0;
    double average_ = 1.0;
    double meanSquare_ = 0.0;
    double followed_ = static_cast<double>(kFloorDb);
    LevelDetection detection_ = LevelDetection::Peak;
};

} // namespace keel::dsp
