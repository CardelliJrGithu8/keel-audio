#pragma once

#include <cstdint>

// The live clock (docs/adr/0053-live-clock.md): where a block processed live sits on the machine's
// monotonic clock, for a model that plays a live external stream - a camera, a network controller -
// by the times its samples were captured. Virtual Theremin's ask, its KEEL_AUDIT.md §5.2, 2026-10-03.
//
// A model never reads a clock (docs/REALTIME_SAFETY.md RS-2). What it reads instead is Block::live: a
// straight line from the instance's STREAM to base::monotonicNanos, the clock other processes on the
// machine stamp with (QueryPerformanceCounter on Windows).
//
// The stream is every frame the instance processed since it was activated, counted without the host's
// locates and loops. Those move Block::position and never move the stream. A block holds stream
// frames [live->frame, live->frame + frames).
//
// The Instance draws the line through the time each block's realtime scope started
// (rt::Realtime::startNanos, read once already for the block's timing). A filter sits in between
// (LiveClockFilter), so the wake jitter of the host's callbacks never reaches what a model places by it.
//
// Block::live is null whenever a block is not processed live: rendered offline (FlagOffline), or
// rendered ahead of the play head (FlagPrefetch). Then the block is not heard when it runs. An offline
// render therefore cannot depend on the clock, and a model plays whatever recorded the stream instead,
// its automation say.
//
// Placing by the line: a sample captured at time t, played after a fixed delay d the model chose, is
// due at stream frame frameAt(t + d). Positions computed under one epoch compare. Across a change of
// epoch they do not: the line restarted, after an activation, a reset, a gap in the blocks, or a
// stretch processed offline or ahead.

namespace keel::processor {

struct LiveClock {
    std::uint64_t frame = 0;        ///< the block's first frame on the stream
    std::uint64_t anchorFrame = 0;  ///< a frame on the stream ...
    std::int64_t anchorNanos = 0;   ///< ... and the clock's reading there
    double nanosPerFrame = 0.0;     ///< the line's slope: one frame's length on the clock, as measured
    std::uint32_t epoch = 0;        ///< changes whenever the line restarts
    std::uint64_t epochFrame = 0;   ///< the stream frame at which this epoch's line began

    /// The stream frame, with its fraction, at which the clock reads `nanos`.
    [[nodiscard]] constexpr double frameAt(std::int64_t nanos) const noexcept {
        return static_cast<double>(anchorFrame) + static_cast<double>(nanos - anchorNanos) / nanosPerFrame;
    }
    /// The clock's reading at stream frame `streamFrame`, to the nearest nanosecond.
    [[nodiscard]] constexpr std::int64_t nanosAt(std::uint64_t streamFrame) const noexcept {
        const double offset =
            static_cast<double>(static_cast<std::int64_t>(streamFrame) - static_cast<std::int64_t>(anchorFrame)) * nanosPerFrame;
        return anchorNanos + static_cast<std::int64_t>(offset < 0.0 ? offset - 0.5 : offset + 0.5);
    }
};

/// The filter behind Block::live: a second-order delay-locked loop over the times blocks start
/// (F. Adriaensen, "Using a DLL to filter time", 2005, written here per frame, so blocks of any size
/// may follow each other). Each block's start time, as the host's callback woke, is compared with
/// where the line predicted it. A share of the difference moves the line, and a smaller share its
/// slope. So the line settles on the blocks' mean timing and follows the audio device's clock as it
/// drifts against the machine's.
///
/// What it is fed is limited to a few times the jitter it has been seeing: Windows wakes a callback
/// late by many milliseconds now and then, and one such block, taken whole, bent the slope by a
/// thousandth (measured 2026-10-03). The limit grows within a few dozen blocks when the
/// differences stay large, so a host whose timing really moved is followed.
///
/// One filter per instance, updated on the audio thread; configure() and restart() on Control while no
/// block runs, or on the audio thread. Realtime-safe: no allocation, a bounded handful of
/// arithmetic per block.
class LiveClockFilter {
public:
    /// How fast the line follows the measured times: about a second to settle, and callback jitter
    /// reduced by roughly the square root of the block length over the settling time.
    static constexpr double kBandwidthHz = 1.0;
    /// The loop's step for one update, at most: a host's long blocks would otherwise overshoot.
    static constexpr double kMaxStep = 0.5;
    /// A block this far from the line, or two blocks' length if that is more, restarts it: the host
    /// stopped calling for a while, or processed a stretch that was not heard live.
    static constexpr double kRestartNanos = 50.0e6;
    /// The slope never leaves the nominal one by more than this share: a real audio device's clock is
    /// off by less than a thousandth, and a host that runs faster than real time unflagged is not live.
    static constexpr double kSlopeRange = 0.01;
    /// The loop takes a difference up to this many times the mean difference it has been seeing...
    static constexpr double kLimitDeviations = 4.0;
    /// ...and never less than this, however clean the timing: 20 microseconds.
    static constexpr double kLeastLimitNanos = 20.0e3;
    /// How much of each new difference the mean takes: about fifty blocks' memory.
    static constexpr double kDeviationShare = 0.02;
    /// The mean difference a new line starts with: a millisecond, until the blocks say otherwise.
    static constexpr double kFirstDeviationNanos = 1.0e6;

    /// The stream's sample rate. The next update restarts the line from the nominal slope.
    void configure(double sampleRate) noexcept {
        rate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
        nominal_ = 1.0e9 / rate_;
        slope_ = nominal_;
        started_ = false;
    }

    /// The next update restarts the line, keeping the slope it has learned: the two clocks run at the
    /// same ratio after a gap as before it.
    void restart() noexcept { started_ = false; }

    /// The block that begins at stream frame `frame` started at `startNanos` on base::monotonicNanos.
    /// Returns the line through it, valid until the next update.
    const LiveClock& update(std::uint64_t frame, std::uint64_t startNanos) noexcept {
        const double raw = static_cast<double>(startNanos);
        if (started_ && frame > lastFrame_) {
            const double frames = static_cast<double>(frame - lastFrame_);
            const double length = frames * slope_; // the time between the two blocks' starts, as predicted
            const double predicted = time_ + length;
            double error = raw - predicted;
            const double restartAt = kRestartNanos > 2.0 * length ? kRestartNanos : 2.0 * length;
            if (error > restartAt || error < -restartAt) {
                started_ = false;
            } else {
                // A callback far later than the jitter so far moves the line no more than one a few
                // deviations late, and never more than one a block late.
                double limit = kLimitDeviations * deviation_;
                limit = limit < kLeastLimitNanos ? kLeastLimitNanos : (limit > length ? length : limit);
                error = error > limit ? limit : (error < -limit ? -limit : error);
                deviation_ += kDeviationShare * ((error < 0.0 ? -error : error) - deviation_);
                double step = 6.283185307179586 * kBandwidthHz * frames / rate_;
                step = step > kMaxStep ? kMaxStep : step;
                time_ = predicted + 1.4142135623730951 * step * error;
                slope_ += step * step * error / frames;
                const double low = nominal_ * (1.0 - kSlopeRange);
                const double high = nominal_ * (1.0 + kSlopeRange);
                slope_ = slope_ < low ? low : (slope_ > high ? high : slope_);
                lastFrame_ = frame;
            }
        }
        if (!started_) {
            started_ = true;
            time_ = raw;
            lastFrame_ = frame;
            deviation_ = kFirstDeviationNanos;
            ++epoch_;
            epochFrame_ = frame;
        }
        clock_.frame = frame;
        clock_.anchorFrame = lastFrame_;
        clock_.anchorNanos = static_cast<std::int64_t>(time_ + 0.5);
        clock_.nanosPerFrame = slope_;
        clock_.epoch = epoch_;
        clock_.epochFrame = epochFrame_;
        return clock_;
    }

    [[nodiscard]] const LiveClock& clock() const noexcept { return clock_; }

private:
    double rate_ = 48000.0;
    double nominal_ = 1.0e9 / 48000.0;
    double slope_ = 1.0e9 / 48000.0; ///< nanoseconds per frame, as measured
    double time_ = 0.0;              ///< the line's time at lastFrame_
    double deviation_ = kFirstDeviationNanos; ///< the mean size of the differences the loop has taken
    std::uint64_t lastFrame_ = 0;
    std::uint32_t epoch_ = 0;
    std::uint64_t epochFrame_ = 0;
    bool started_ = false;
    LiveClock clock_{};
};

} // namespace keel::processor
