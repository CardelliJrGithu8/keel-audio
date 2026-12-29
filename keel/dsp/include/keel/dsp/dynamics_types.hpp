#pragma once

#include <keel/dsp/smoother.hpp>
#include <keel/dsp/types.hpp>

#include <cstdint>

// Types shared by the dynamics processors (dsp::LinkedCompressor, dsp::LookaheadLimiter).
// docs/DYNAMICS.md describes how each processor uses them.

namespace keel::dsp {

/// How the channels of a dynamics processor share their gain.
enum class ChannelLink : std::uint8_t {
    Off,  ///< every channel is reduced by its own detection
    Max,  ///< every channel follows the channel that needs the most reduction
    Mean, ///< every channel follows the mean of the key powers (compressor only)
};

/// Gain reduction in dB (>= 0).
struct GainReductionReading {
    float currentDb = 0.0f;  ///< at the last frame processed
    float blockMaxDb = 0.0f; ///< the largest over the frames of the last process() call with frames > 0
};

namespace detail {

/// Two ExpSmoothers in cascade, ticked once per control interval. A step starts with zero slope, so
/// per-sample ramps between ticks join without a kink; it settles 99 % in about 1.44 times one stage's
/// time. Trivially copyable; every member is realtime-safe (configure() calls exp() twice, at prepare).
struct CascadeGlide {
    ExpSmoother first;
    ExpSmoother second;

    void configure(float seconds, double sampleRate, Frames interval) noexcept {
        first.configure(seconds, sampleRate, interval);
        second.configure(seconds, sampleRate, interval);
    }
    void setTarget(float target) noexcept { first.setTarget(target); }
    /// Both stages jump to `value` (no glide).
    void jump(float value) noexcept {
        first.snap(value);
        second.snap(value);
    }
    /// Both stages jump to the current target.
    void snap() noexcept { jump(first.target()); }
    [[nodiscard]] bool settled() const noexcept { return first.settled() && second.settled(); }
    [[nodiscard]] float tick() noexcept {
        second.setTarget(first.tick());
        return second.tick();
    }
};

} // namespace detail

} // namespace keel::dsp
