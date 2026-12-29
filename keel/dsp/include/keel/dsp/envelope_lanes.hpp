#pragma once

#include <keel/dsp/envelope.hpp>

#include <cmath>
#include <cstdint>

// Envelope lanes (docs/DSP_DESIGN.md §9): structure-of-arrays state for N ADSR envelopes that share
// one set of times (a modulation source's envelopes, one per voice). The times, the sustain level
// and the stage coefficients are one copy, derived exactly as dsp::Adsr derives them; the per-lane
// state is the Adsr's (level, attack step, attack ticks left, stage) as floats, so a kernel compiled
// per instruction-set target (detail/envelope_lane_kernels.hpp) advances every lane at once by
// computing every stage and selecting per lane. tick(lane) is the scalar edition and follows
// Adsr::tick expression for expression, so a lane is an Adsr with the same times bit for bit
// through gates, retriggers and live time changes. Every member is realtime-safe; the struct is
// trivially copyable and owns no memory.

namespace keel::dsp {

template <int N>
struct AdsrLanes {
    static constexpr int kLanes = N;
    /// The stages as lane values: Adsr::Stage's order.
    static constexpr float kIdle = 0.0f;
    static constexpr float kAttack = 1.0f;
    static constexpr float kDecay = 2.0f;
    static constexpr float kSustain = 3.0f;
    static constexpr float kRelease = 4.0f;

    // Shared by every lane.
    double ticksPerSecond = 1.0;
    float attackSeconds = 0.0f;
    float decaySeconds = 0.0f;
    float releaseSeconds = 0.0f;
    float sustain = 1.0f;
    float decayCoef = 0.01f;     // kDecayConvergence^(1/1)
    float releaseCoef = 1.0e-4f; // kReleaseConvergence^(1/1)
    std::int32_t attackTicks = 1;
    std::int32_t decayTicks = 1;
    std::int32_t releaseTicks = 1;
    // Per lane. The attack ticks left and the stage are floats (exact: ticks stay far below 2^24).
    float y[static_cast<std::size_t>(N)] = {};
    float attackStep[static_cast<std::size_t>(N)] = {};
    float attackRemaining[static_cast<std::size_t>(N)] = {};
    float stage[static_cast<std::size_t>(N)] = {};

    /// Binds every lane to a tick rate of sampleRate / period ticks per second (Adsr::configure).
    void configure(double sampleRate, Frames period) noexcept {
        KEEL_ASSERT(sampleRate > 0.0);
        KEEL_ASSERT(period >= 1);
        ticksPerSecond = sampleRate / static_cast<double>(period);
        updateCoefficients();
    }
    /// The four ADSR parameters for every lane (Adsr::setTimes: times clamped to
    /// [0, kMaxEnvelopeSeconds], the sustain level to [0, 1], NaN to 0).
    void setTimes(float attackS, float decayS, float sustain01, float releaseS) noexcept {
        attackSeconds = attackS;
        decaySeconds = decayS;
        releaseSeconds = releaseS;
        sustain = (sustain01 > 0.0f) ? (sustain01 < 1.0f ? sustain01 : 1.0f) : 0.0f; // NaN -> 0
        updateCoefficients();
    }
    /// Note on (true) starts a lane's attack from its current level from any stage; note off
    /// (false) starts a release from the current level unless the lane is idle (Adsr::gate).
    void gate(int lane, bool on) noexcept {
        if (on) {
            stage[lane] = kAttack;
            attackRemaining[lane] = static_cast<float>(attackTicks);
            attackStep[lane] = (1.0f - y[lane]) / static_cast<float>(attackTicks);
        } else if (stage[lane] != kIdle) {
            stage[lane] = kRelease;
        }
    }
    /// Silences a lane and returns it to idle; the times are kept (Adsr::reset).
    void reset(int lane) noexcept {
        y[lane] = 0.0f;
        attackStep[lane] = 0.0f;
        attackRemaining[lane] = 0.0f;
        stage[lane] = kIdle;
    }
    /// Advances one lane by one tick and returns its level: Adsr::tick expression for expression
    /// (the scalar edition the kernels follow).
    float tick(int lane) noexcept {
        if (stage[lane] == kAttack) {
            y[lane] += attackStep[lane];
            attackRemaining[lane] -= 1.0f;
            if (attackRemaining[lane] <= 0.0f) {
                y[lane] = 1.0f;
                stage[lane] = kDecay;
            }
        } else if (stage[lane] == kDecay) {
            y[lane] = approach(y[lane], sustain, decayCoef);
            if (std::fabs(y[lane] - sustain) <= kEnvelopeIdleLevel) {
                stage[lane] = kSustain;
            }
        } else if (stage[lane] == kSustain) {
            y[lane] = approach(y[lane], sustain, decayCoef);
        } else if (stage[lane] == kRelease) {
            y[lane] *= releaseCoef;
            if (y[lane] <= kEnvelopeIdleLevel) {
                y[lane] = 0.0f;
                stage[lane] = kIdle;
            }
        } else {
            y[lane] = 0.0f;
        }
        return y[lane];
    }
    /// False only while idle, where the level is exactly 0.
    [[nodiscard]] bool active(int lane) const noexcept { return stage[lane] != kIdle; }
    [[nodiscard]] float value(int lane) const noexcept { return y[lane]; }
    [[nodiscard]] Adsr::Stage stageOf(int lane) const noexcept {
        return static_cast<Adsr::Stage>(static_cast<int>(stage[lane]));
    }

    /// One one-pole step toward `target`, snapping at the denormal guard (Adsr::approach).
    [[nodiscard]] static float approach(float y0, float target, float coefficient) noexcept {
        const float next = target + coefficient * (y0 - target);
        return (std::fabs(next - target) <= kEnvelopeDenormalGuard) ? target : next;
    }

private:
    void updateCoefficients() noexcept {
        attackTicks = envelope_detail::ticksFor(attackSeconds, ticksPerSecond);
        decayTicks = envelope_detail::ticksFor(decaySeconds, ticksPerSecond);
        releaseTicks = envelope_detail::ticksFor(releaseSeconds, ticksPerSecond);
        decayCoef = envelope_detail::approachCoefficient(kDecayConvergence, decayTicks);
        releaseCoef = envelope_detail::approachCoefficient(kReleaseConvergence, releaseTicks);
    }
};

} // namespace keel::dsp
