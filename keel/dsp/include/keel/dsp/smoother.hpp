#pragma once

// Control-rate parameter smoothers: one tick per control period (period == 1 gives per-sample
// smoothing). Both classes are trivially copyable value types so a parameter set can hold
// contiguous arrays of them, and every member function is real-time safe: no allocation, no
// locks, no I/O; configure() performs at most one libm call.
//
// Time convention (binding, roadmap exit criterion "smoothers reach 99 % in the configured
// time"): `seconds` is the time in which a step is 99 % complete (1 % residual, -40 dB), NOT the
// exponential time constant. 20 ms at 48 kHz with a 32-frame control period is 30 ticks; the
// exponential coefficient is 0.01^(1/30) = 0.857696 and the value after 30 ticks is 0.99000.

#include <keel/base/assert.hpp>
#include <keel/dsp/types.hpp>
#include <keel/dsp/math.hpp>

#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <type_traits>

namespace keel::dsp {

/// Residual fraction of a step remaining when the configured smoothing time has elapsed.
inline constexpr double kSettleFraction = 0.01;

/// ln(kSettleFraction); lets ExpSmoother::configure() use a single exp().
inline constexpr double kLnSettleFraction = -4.605170185988091368;

/// Longest smoothing time accepted; longer requests clamp to it.
inline constexpr float kMaxSmoothingSeconds = 60.0f;

namespace smoother_detail {

/// Converts a smoothing time to control ticks. `seconds` is clamped to
/// [0, kMaxSmoothingSeconds]; NaN counts as 0. Preconditions: sampleRate > 0, period >= 1.
[[nodiscard]] inline double ticksFor(float seconds, double sampleRate, Frames period) noexcept
{
    KEEL_ASSERT(sampleRate > 0.0);
    KEEL_ASSERT(period >= 1);
    const double s = static_cast<double>(seconds);
    const double maxSeconds = static_cast<double>(kMaxSmoothingSeconds);
    const double clamped = (s > 0.0) ? (s < maxSeconds ? s : maxSeconds) : 0.0;
    return clamped * sampleRate / static_cast<double>(period);
}

/// The float next to `from` in the direction of `toward`, without a libm call. Preconditions: both
/// finite and different. Never passes `toward`: when the two are adjacent it returns `toward`.
[[nodiscard]] inline float nextToward(float from, float toward) noexcept
{
    if (from == 0.0f) {
        constexpr float tiny = std::numeric_limits<float>::denorm_min();
        return toward > 0.0f ? tiny : -tiny;
    }
    // The magnitude of a float grows with its bit pattern, whatever its sign.
    const bool growing = (toward > from) == (from > 0.0f);
    const auto bits = std::bit_cast<std::uint32_t>(from);
    return std::bit_cast<float>(growing ? bits + 1u : bits - 1u);
}

}  // namespace smoother_detail

/// One-pole exponential smoother with settle detection.
///
/// Thread role: any single role owns an instance; typically the audio thread ticks it once per
/// control period. Every member is real-time safe (no allocation, no locks); configure() calls
/// exp() once and may therefore be used at tick rate to change the smoothing time.
///
/// Behaviour:
/// * `seconds` is the time to reach 99 % of a step (see the header comment); clamped to
///   [0, kMaxSmoothingSeconds]; 0 (or NaN) makes the next tick land on the target.
/// * tick() computes y = target + a * (y - target). When the residual |y - target| falls within
///   the settle limit the value snaps to the target exactly and settled() becomes true; from then
///   on tick() returns the target without arithmetic until the next setTarget(). The limit is
///   max(settleThreshold, |target| * kRelativeSettle): the absolute threshold (default 1e-6)
///   serves values near unity, the relative term (4-8 ulps of the target) prevents a residual of
///   one ulp from stalling the exponential when |target| is large.
/// * Snapping keeps the residual out of the denormal range and makes "changed this tick" gating
///   converge.
/// * Single precision cannot take a step smaller than half an ulp of the value: once (1 - a) of
///   the residual falls under that, target + a * (value - target) rounds back to the value it
///   started from. For values between 0.25 and 1 that happens above the 1e-6 settle limit once
///   1 - a is under 0.015 to 0.03 - from 0.1-0.2 s at 48 kHz with a 32-frame tick, from 3-6 ms per
///   sample - and the exponential used to stall there for good: 5.8e-4 short at 60 s per tick,
///   1.9e-2 short at 60 s per sample (outside the 99 % convention for any step under 1.9), and
///   never settled. A tick that would not move now moves one ulp toward the target
///   instead, so the last stretch of a long approach is linear in ulps, continuous, and settles;
///   before that point every tick is exactly the plain recurrence (2026-09-30 review, K8).
/// * Values are expected to be finite; a NaN target never settles.
class ExpSmoother {
public:
    /// Relative settle limit: 2^-21 of |target|, i.e. between 4 and 8 ulps of the target.
    static constexpr float kRelativeSettle = 4.76837158203125e-7f;

    /// Sets the 99 % time. Real-time safe (one exp()). Preconditions: sampleRate > 0, period >= 1.
    /// Applies immediately to an in-flight transition.
    void configure(float seconds, double sampleRate, Frames period) noexcept
    {
        const double ticks = smoother_detail::ticksFor(seconds, sampleRate, period);
        a_ = (ticks > 0.0) ? static_cast<float>(std::exp(kLnSettleFraction / ticks)) : 0.0f;
        if (a_ >= 1.0f) {
            a_ = 0.99999994f;  // keep the pole strictly inside the unit circle
        }
    }

    /// Starts a transition from the current value; settled() becomes false unless already there.
    void setTarget(float newTarget) noexcept
    {
        target_ = newTarget;
        settled_ = (y_ == newTarget);
    }

    /// Jumps value and target to `newValue` (no transition).
    void snap(float newValue) noexcept
    {
        y_ = newValue;
        target_ = newValue;
        settled_ = true;
    }

    /// Advances one control tick and returns the new value. Real-time safe.
    float tick() noexcept
    {
        if (settled_) {
            return y_;
        }
        const float next = target_ + a_ * (y_ - target_);
        // A step too small for single precision rounds back to y_ and would stall the approach short
        // of the target for good; move one ulp instead (a NaN never compares equal, so never here).
        y_ = next != y_ ? next : smoother_detail::nextToward(y_, target_);
        const float residual = std::fabs(y_ - target_);
        const float relative = std::fabs(target_) * kRelativeSettle;
        const float limit = threshold_ > relative ? threshold_ : relative;
        if (residual <= limit) {
            y_ = target_;
            settled_ = true;
        }
        return y_;
    }

    [[nodiscard]] float value() const noexcept { return y_; }
    [[nodiscard]] float target() const noexcept { return target_; }
    /// True when value() == target() and tick() no longer computes.
    [[nodiscard]] bool settled() const noexcept { return settled_; }
    /// The per-tick coefficient `a` (0 when seconds == 0).
    [[nodiscard]] float coefficient() const noexcept { return a_; }
    [[nodiscard]] float settleThreshold() const noexcept { return threshold_; }

    /// Absolute residual below which the value snaps to the target. Precondition: >= 0.
    void setSettleThreshold(float newThreshold) noexcept
    {
        KEEL_ASSERT(newThreshold >= 0.0f);
        threshold_ = newThreshold;
    }

private:
    float y_ = 0.0f;
    float target_ = 0.0f;
    float a_ = 0.0f;
    float threshold_ = 1.0e-6f;
    bool settled_ = true;
};

static_assert(std::is_trivially_copyable_v<ExpSmoother>);

/// Constant-time linear ramp: every transition takes exactly the configured number of ticks and
/// lands on the target bit-exactly.
///
/// Thread role: single owner, typically ticked by the audio thread once per control period.
/// Every member is real-time safe (no allocation, no locks, no libm calls).
///
/// Behaviour:
/// * `seconds` is clamped to [0, kMaxSmoothingSeconds] and rounded to ticks, minimum 1, so
///   seconds == 0 lands on the next tick.
/// * setTarget() restarts the ramp from the current value with the full duration (a retarget
///   mid-ramp restarts, it does not continue the old slope). setTarget() with the current value
///   completes immediately.
/// * configure() while a ramp is in flight restarts it from the current value with the new
///   duration.
/// * The last tick assigns the target exactly instead of accumulating `step`, so there is no
///   residual and settled() is a true steady state.
/// * A step under half an ulp of the value rounds back to the value, and the ramp used to hold
///   there and jump to the target on its last tick: 1.0 to 1.001 over 100 000 ticks never moved
///   before the last (found by the DSP library's OR-009 review, 2026-10-06). A tick that would not
///   move now moves one ulp toward the target instead, ExpSmoother's rule (K8): such a ramp
///   reaches its target early, at one ulp a tick, never more than k ulps from the line after k
///   ticks. Every tick that moves is the plain sum it always was.
///
/// TWO LAWS (2026-11-12, the owner's choice of 2026-11-12 for the framework review's finding; ADR-0054).
/// * RampLaw::Summed is everything above: the value is a running sum of `step`, and the target is
///   assigned on the last tick. The sum drifts from the line by what its additions round away, and for
///   a step of a few ulps it drifts past the target: 1.0 to 1.0001 over 1 119 ticks passes its target at
///   tick 839 and steps back 279 ulps on the last. It is what every ramp did until 2026-11-12 and what
///   every saved sound was made with, so it is the default and its bits do not change.
/// * RampLaw::Exact computes tick k of n as start + (target - start) * k / n: three roundings a tick,
///   whatever k is, so it stays within a few ulps of the line however long the ramp (under 2 measured,
///   where the summed law is off by 133 over the same ramps), moves one way only, never passes the
///   target, and is on the target at the last tick with nothing to correct. A step under half an ulp
///   simply holds until the line has moved half an ulp.
/// A product chooses by its engine version (processor::EngineVersions::exactRampsFrom): a sound saved
/// on an older version keeps the law it was made with. setLaw() may be called at any time between
/// ticks; a ramp in flight continues on the line from where it started, a step of rounding size.
enum class RampLaw : std::uint8_t { Summed, Exact };

class LinearRamp {
public:
    void setLaw(RampLaw law) noexcept { law_ = law; }
    [[nodiscard]] RampLaw law() const noexcept { return law_; }

    /// Sets the ramp duration. Preconditions: sampleRate > 0, period >= 1. Real-time safe.
    void configure(float seconds, double sampleRate, Frames period) noexcept
    {
        const double ticks = smoother_detail::ticksFor(seconds, sampleRate, period);
        const auto rounded = static_cast<std::int32_t>(fastFloor(ticks + 0.5));
        total_ = rounded < 1 ? 1 : rounded;
        if (remaining_ > 0) {
            plan();
        }
    }

    /// Starts a ramp from the current value to `newTarget` over the configured duration.
    void setTarget(float newTarget) noexcept
    {
        target_ = newTarget;
        plan();
    }

    /// Jumps value and target to `newValue` (no ramp).
    void snap(float newValue) noexcept
    {
        y_ = newValue;
        target_ = newValue;
        step_ = 0.0f;
        remaining_ = 0;
    }

    /// Advances one control tick and returns the new value. Real-time safe.
    float tick() noexcept
    {
        if (remaining_ == 0) {
            return y_;
        }
        if (law_ == RampLaw::Exact) {
            if (--remaining_ == 0) {
                y_ = target_;
                return y_;
            }
            // Each operation is monotone in the count, so the value never turns back; the last
            // rounding could still carry it a hair past the target, which the comparison takes away.
            const float fraction = static_cast<float>(total_ - remaining_) / static_cast<float>(total_);
            const float next = start_ + (target_ - start_) * fraction;
            y_ = target_ >= start_ ? (next < target_ ? next : target_) : (next > target_ ? next : target_);
            return y_;
        }
        // A step too small for single precision rounds back to y_; move one ulp instead (see above), and
        // once there stay: nextToward() steps off a value equal to its target.
        const float next = y_ + step_;
        y_ = next != y_ ? next : (y_ != target_ ? smoother_detail::nextToward(y_, target_) : y_);
        if (--remaining_ == 0) {
            y_ = target_;
        }
        return y_;
    }

    [[nodiscard]] float value() const noexcept { return y_; }
    [[nodiscard]] float target() const noexcept { return target_; }
    /// True when value() == target() and no ticks remain.
    [[nodiscard]] bool settled() const noexcept { return remaining_ == 0; }
    /// Ticks of a full transition (>= 1).
    [[nodiscard]] std::int32_t totalTicks() const noexcept { return total_; }
    /// Ticks left in the current transition (0 when settled).
    [[nodiscard]] std::int32_t remainingTicks() const noexcept { return remaining_; }

private:
    void plan() noexcept
    {
        if (target_ == y_) {
            remaining_ = 0;
            step_ = 0.0f;
            return;
        }
        remaining_ = total_;
        start_ = y_;
        step_ = (target_ - y_) / static_cast<float>(total_);
    }

    float y_ = 0.0f;
    float target_ = 0.0f;
    float step_ = 0.0f;
    float start_ = 0.0f; ///< where the ramp in flight began (the exact law's line)
    std::int32_t remaining_ = 0;
    std::int32_t total_ = 1;
    RampLaw law_ = RampLaw::Summed;
};

static_assert(std::is_trivially_copyable_v<LinearRamp>);

}  // namespace keel::dsp
