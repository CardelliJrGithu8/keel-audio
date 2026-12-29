#pragma once

// Tick-rate ADSR envelope: one tick per control period (period == 1 gives per-sample
// resolution). Adsr is a trivially copyable value type so a voice pool can hold contiguous
// arrays of them, and every member function is real-time safe: no allocation, no locks, no
// I/O; configure() and setTimes() perform at most three pow() calls and may therefore be
// called at tick rate.
//
// Click freedom is a property of the stage rules, not of a post-filter (docs/architecture/04,
// numerical hygiene, and the util critique's "Adsr click sources"):
//
//   * Every stage transition starts from the CURRENT output value. gate(true) from any stage
//     (Idle, Attack, Decay, Sustain, Release) restarts Attack from the level the envelope is
//     at, so a legato retrigger during a release never drops to zero first.
//   * Attack is a straight line from the current level to 1 over attackTicks; the per-tick
//     step is therefore at most 1 / attackTicks.
//   * Decay and Sustain are one and the same one-pole approach to the LIVE sustain parameter,
//     re-read every tick, so changing the sustain level while a note is held glides with the
//     decay coefficient instead of jumping. Stage::Sustain is reached when the residual falls
//     below kEnvelopeIdleLevel and is a display distinction only: the arithmetic is identical.
//   * Release is a one-pole approach to 0 from the current level; the envelope becomes Idle
//     when the value reaches kEnvelopeIdleLevel (-80 dB) and is then exactly 0.
//
// Time convention (binding, same 99 % convention as dsp::ExpSmoother): a stage time is
// converted to ticks with ticks = max(1, round(seconds * sampleRate / period)), so a time of 0
// gives a single-tick jump and never divides by zero. decayCoefficient() is
// kDecayConvergence^(1/decayTicks), i.e. the decay is 99 % complete after decaySeconds;
// releaseCoefficient() is kReleaseConvergence^(1/releaseTicks), i.e. releaseSeconds is the
// time from unity to silence (-80 dB), which is when the envelope reports inactive.

#include <keel/base/assert.hpp>
#include <keel/dsp/types.hpp>
#include <keel/dsp/math.hpp>

#include <cmath>
#include <cstdint>
#include <type_traits>

namespace keel::dsp {

/// Longest stage time accepted; longer requests clamp to it (NaN counts as 0).
inline constexpr float kMaxEnvelopeSeconds = 60.0f;

/// Level at which a release is finished: -80 dB. Also the residual at which Decay is
/// considered to have arrived at the sustain level (a display distinction only).
inline constexpr float kEnvelopeIdleLevel = 1.0e-4f;

/// Residual of a decay step after decaySeconds: 1 %, matching dsp::kSettleFraction.
inline constexpr double kDecayConvergence = 0.01;

/// Residual of a release after releaseSeconds: -80 dB, i.e. releaseSeconds is the time from
/// unity to silence.
inline constexpr double kReleaseConvergence = 1.0e-4;

/// Residual below which Decay/Sustain snaps onto the sustain level. Purely denormal hygiene
/// (-180 dB, far below kEnvelopeIdleLevel and below any audible or measurable step): holding a
/// note with sustain == 0 would otherwise let y - sustain decay geometrically into the
/// denormal range after a couple of seconds. See docs/architecture/04, numerical hygiene.
inline constexpr float kEnvelopeDenormalGuard = 1.0e-9f;

namespace envelope_detail {

/// Converts a stage time to control ticks, minimum 1. `seconds` is clamped to
/// [0, kMaxEnvelopeSeconds]; NaN counts as 0. Precondition: ticksPerSecond > 0 and the product
/// stays well inside the int32 range (60 s at 192 kHz per-sample is 1.2e7 ticks).
[[nodiscard]] inline std::int32_t ticksFor(float seconds, double ticksPerSecond) noexcept
{
    const double s = static_cast<double>(seconds);
    const double maxSeconds = static_cast<double>(kMaxEnvelopeSeconds);
    const double clamped = (s > 0.0) ? (s < maxSeconds ? s : maxSeconds) : 0.0;  // NaN -> 0
    const auto ticks = static_cast<std::int32_t>(fastFloor(clamped * ticksPerSecond + 0.5));
    return ticks < 1 ? 1 : ticks;
}

/// The per-tick coefficient of a one-pole stage that leaves `residual` of a step after
/// `ticks` ticks: residual^(1/ticks), computed in double and rounded once. Coefficients that
/// round up to 1 (times far beyond kMaxEnvelopeSeconds cannot reach this, but a caller with a
/// pathological sample rate could) are pulled back inside the unit circle so a stage always
/// terminates. Precondition: ticks >= 1, 0 < residual < 1.
[[nodiscard]] inline float approachCoefficient(double residual, std::int32_t ticks) noexcept
{
    KEEL_ASSERT(ticks >= 1);
    const double a = std::pow(residual, 1.0 / static_cast<double>(ticks));
    const auto coefficient = static_cast<float>(a);
    return (coefficient < 1.0f) ? coefficient : 0.99999994f;
}

}  // namespace envelope_detail

/// Click-free ADSR envelope generator, advanced once per control tick.
///
/// Thread role: a single role owns an instance; typically the audio thread ticks it once per
/// control period and gates it from note events. Every member is real-time safe (no
/// allocation, no locks, no I/O). configure() and setTimes() call pow() at most three times.
///
/// Preconditions: configure() before the first tick (an unconfigured envelope runs at one tick
/// per second, which makes every stage a single tick); sampleRate > 0; period >= 1.
///
/// Conventions, all binding and covered by tests:
/// * setTimes() clamps every time to [0, kMaxEnvelopeSeconds] and the sustain level to [0, 1];
///   NaN maps to 0.
/// * Changing the times or the sustain level takes effect immediately, except that an attack
///   already in flight keeps the ramp it started with (its slope was fixed at gate(true)); a
///   new attack time applies at the next gate(true).
/// * gate(false) while Idle does nothing. gate(true) is always a legato retrigger from the
///   current level, so tick() never returns a value that jumps down by more than
///   max(1 - decayCoefficient(), 1 - releaseCoefficient()) times the current level, and never
///   jumps up by more than attackStep().
/// * The output stays in [0, 1] (the attack ramp's last tick assigns exactly 1) and is exactly
///   0 while Idle.
class Adsr {
public:
    /// Envelope stages. Sustain differs from Decay only in what stage() reports.
    enum class Stage { Idle, Attack, Decay, Sustain, Release };

    /// Binds the envelope to a tick rate of sampleRate / period ticks per second and rederives
    /// the stage coefficients from the times last given to setTimes(). Real-time safe.
    /// Preconditions: sampleRate > 0, period >= 1.
    void configure(double sampleRate, Frames period) noexcept
    {
        KEEL_ASSERT(sampleRate > 0.0);
        KEEL_ASSERT(period >= 1);
        ticksPerSecond_ = sampleRate / static_cast<double>(period);
        updateCoefficients();
    }

    /// Sets the four ADSR parameters. Times are in seconds and clamped to
    /// [0, kMaxEnvelopeSeconds]; the sustain level is clamped to [0, 1]. Real-time safe.
    void setTimes(float attackS, float decayS, float sustain01, float releaseS) noexcept
    {
        attackSeconds_ = attackS;
        decaySeconds_ = decayS;
        releaseSeconds_ = releaseS;
        sustain_ = (sustain01 > 0.0f) ? (sustain01 < 1.0f ? sustain01 : 1.0f) : 0.0f;  // NaN -> 0
        updateCoefficients();
    }

    /// Note on (true) starts an attack from the current level from any stage; note off (false)
    /// starts a release from the current level unless the envelope is already Idle.
    void gate(bool on) noexcept
    {
        if (on) {
            stage_ = Stage::Attack;
            attackRemaining_ = attackTicks_;
            attackStep_ = (1.0f - y_) / static_cast<float>(attackTicks_);
        } else if (stage_ != Stage::Idle) {
            stage_ = Stage::Release;
        }
    }

    /// Advances one control tick and returns the new level. Real-time safe.
    float tick() noexcept
    {
        switch (stage_) {
        case Stage::Attack:
            y_ += attackStep_;
            --attackRemaining_;
            if (attackRemaining_ <= 0) {
                y_ = 1.0f;
                stage_ = Stage::Decay;
            }
            break;
        case Stage::Decay:
            y_ = approach(y_, sustain_, decayCoef_);
            if (std::fabs(y_ - sustain_) <= kEnvelopeIdleLevel) {
                stage_ = Stage::Sustain;
            }
            break;
        case Stage::Sustain:
            y_ = approach(y_, sustain_, decayCoef_);
            break;
        case Stage::Release:
            y_ *= releaseCoef_;
            if (y_ <= kEnvelopeIdleLevel) {
                y_ = 0.0f;
                stage_ = Stage::Idle;
            }
            break;
        case Stage::Idle:
        default:
            y_ = 0.0f;
            break;
        }
        return y_;
    }

    /// Silences the envelope and returns it to Idle. Times and coefficients are kept.
    void reset() noexcept
    {
        y_ = 0.0f;
        attackStep_ = 0.0f;
        attackRemaining_ = 0;
        stage_ = Stage::Idle;
    }

    /// False only in Stage::Idle, where the output is exactly 0.
    [[nodiscard]] bool active() const noexcept { return stage_ != Stage::Idle; }
    [[nodiscard]] Stage stage() const noexcept { return stage_; }
    /// The level last returned by tick().
    [[nodiscard]] float value() const noexcept { return y_; }
    /// The clamped sustain level, re-read by every Decay/Sustain tick.
    [[nodiscard]] float sustain() const noexcept { return sustain_; }
    /// Per-tick increment of the attack ramp in flight (0 outside Attack transitions).
    [[nodiscard]] float attackStep() const noexcept { return attackStep_; }
    /// kDecayConvergence^(1/decayTicks()).
    [[nodiscard]] float decayCoefficient() const noexcept { return decayCoef_; }
    /// kReleaseConvergence^(1/releaseTicks()).
    [[nodiscard]] float releaseCoefficient() const noexcept { return releaseCoef_; }
    [[nodiscard]] std::int32_t attackTicks() const noexcept { return attackTicks_; }
    [[nodiscard]] std::int32_t decayTicks() const noexcept { return decayTicks_; }
    [[nodiscard]] std::int32_t releaseTicks() const noexcept { return releaseTicks_; }
    /// Ticks left in the attack ramp (0 outside Attack).
    [[nodiscard]] std::int32_t attackRemaining() const noexcept { return attackRemaining_; }
    /// Ticks per second, i.e. sampleRate / period as given to configure().
    [[nodiscard]] double tickRate() const noexcept { return ticksPerSecond_; }

private:
    /// One one-pole step toward `target`, snapping when the residual reaches the denormal
    /// guard so a long hold never multiplies denormals.
    [[nodiscard]] static float approach(float y, float target, float coefficient) noexcept
    {
        const float next = target + coefficient * (y - target);
        return (std::fabs(next - target) <= kEnvelopeDenormalGuard) ? target : next;
    }

    void updateCoefficients() noexcept
    {
        attackTicks_ = envelope_detail::ticksFor(attackSeconds_, ticksPerSecond_);
        decayTicks_ = envelope_detail::ticksFor(decaySeconds_, ticksPerSecond_);
        releaseTicks_ = envelope_detail::ticksFor(releaseSeconds_, ticksPerSecond_);
        decayCoef_ = envelope_detail::approachCoefficient(kDecayConvergence, decayTicks_);
        releaseCoef_ = envelope_detail::approachCoefficient(kReleaseConvergence, releaseTicks_);
    }

    double ticksPerSecond_ = 1.0;
    float attackSeconds_ = 0.0f;
    float decaySeconds_ = 0.0f;
    float releaseSeconds_ = 0.0f;
    float sustain_ = 1.0f;
    float y_ = 0.0f;
    float attackStep_ = 0.0f;
    float decayCoef_ = 0.01f;          // kDecayConvergence^(1/1)
    float releaseCoef_ = 1.0e-4f;      // kReleaseConvergence^(1/1)
    std::int32_t attackTicks_ = 1;
    std::int32_t decayTicks_ = 1;
    std::int32_t releaseTicks_ = 1;
    std::int32_t attackRemaining_ = 0;
    Stage stage_ = Stage::Idle;
};

static_assert(std::is_trivially_copyable_v<Adsr>);

}  // namespace keel::dsp
