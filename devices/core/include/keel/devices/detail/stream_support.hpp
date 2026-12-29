#pragma once

#include <keel/audio/buffer.hpp>
#include <keel/audio/ops.hpp>
#include <keel/base/clock.hpp>
#include <keel/devices/device.hpp>
#include <keel/rt/scope.hpp>

#include <atomic>
#include <cstdint>

// Shared pieces of stream implementations: statistics kept in atomics, and the per-callback
// sequence (zero the output, open a realtime scope with the block's length as budget, note when
// the callback started, call the client, account the time). Backends own the thread and the device
// I/O around it. Threads: the stream's realtime thread writes, Control reads.

namespace keel::devices::detail {

class StatsAccumulator {
public:
    void record(std::uint64_t elapsedNanos, std::uint64_t budgetNanos, base::Frames frames) noexcept {
        callbacks_.fetch_add(1, std::memory_order_relaxed);
        frames_.fetch_add(frames, std::memory_order_relaxed);
        last_.store(elapsedNanos, std::memory_order_relaxed);
        std::uint64_t worst = worst_.load(std::memory_order_relaxed);
        while (elapsedNanos > worst && !worst_.compare_exchange_weak(worst, elapsedNanos, std::memory_order_relaxed)) {
        }
        if (budgetNanos > 0 && elapsedNanos > budgetNanos) {
            overruns_.fetch_add(1, std::memory_order_relaxed);
        }
    }
    /// Notes that a callback started at `startNanos` (the realtime scope's own clock reading) and
    /// keeps the largest interval since the previous start. The first start after construction or
    /// resetStart() records nothing. One writer (the stream's thread, or the thread that pumps an
    /// unpaced stream), so a plain load, compare and store is enough; Control only reads.
    void recordStart(std::uint64_t startNanos) noexcept {
        if (lastStart_ != 0 && startNanos > lastStart_) {
            const std::uint64_t gap = startNanos - lastStart_;
            if (gap > worstGap_.load(std::memory_order_relaxed)) {
                worstGap_.store(gap, std::memory_order_relaxed);
            }
        }
        lastStart_ = startNanos;
    }
    /// Forgets the previous start, so that the time a stream spent stopped is not counted as a gap.
    /// Called from a backend's start() before its thread runs; every other statistic carries on.
    void resetStart() noexcept { lastStart_ = 0; }
    void addInputDrops(std::uint64_t frames) noexcept { drops_.fetch_add(frames, std::memory_order_relaxed); }
    /// One capture packet the engine flagged as discontinuous (see countsAsDiscontinuity).
    void addInputDiscontinuity() noexcept { discontinuities_.fetch_add(1, std::memory_order_relaxed); }
    void setRealtimePriority(bool realtime) noexcept { realtime_.store(realtime, std::memory_order_relaxed); }

    [[nodiscard]] StreamStats snapshot() const noexcept {
        StreamStats s;
        s.callbacks = callbacks_.load(std::memory_order_relaxed);
        s.framesProcessed = frames_.load(std::memory_order_relaxed);
        s.overruns = overruns_.load(std::memory_order_relaxed);
        s.inputDrops = drops_.load(std::memory_order_relaxed);
        s.worstNanos = worst_.load(std::memory_order_relaxed);
        s.lastNanos = last_.load(std::memory_order_relaxed);
        s.realtimePriority = realtime_.load(std::memory_order_relaxed);
        s.worstStartGapNanos = worstGap_.load(std::memory_order_relaxed);
        s.inputDiscontinuities = discontinuities_.load(std::memory_order_relaxed);
        return s;
    }

private:
    std::atomic<std::uint64_t> callbacks_{0};
    std::atomic<std::uint64_t> frames_{0};
    std::atomic<std::uint64_t> overruns_{0};
    std::atomic<std::uint64_t> drops_{0};
    std::atomic<std::uint64_t> worst_{0};
    std::atomic<std::uint64_t> last_{0};
    std::atomic<bool> realtime_{false};
    std::atomic<std::uint64_t> worstGap_{0};
    std::uint64_t lastStart_ = 0; ///< the writer's own; 0: no start since construction or resetStart()
    std::atomic<std::uint64_t> discontinuities_{0};
};

/// Whether a capture packet counts toward StreamStats::inputDiscontinuities: the engine flagged it
/// as discontinuous (WASAPI's AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY, passed in as a bool so that
/// this header needs no Windows headers) and it is not the first packet since the stream started.
/// The first packet's flag says nothing about a glitch: the engine may set it on a fresh client
/// and did on every fresh client measured here. The packet's data is kept either way.
[[nodiscard]] constexpr bool countsAsDiscontinuity(bool flagged, bool primed) noexcept { return flagged && primed; }

/// Runs one callback: zeroes the output, hands the client a realtime token and accounts the time.
/// `context` belongs to the calling (stream) thread.
inline void runCallback(rt::RealtimeThreadContext& context, StreamClient& client, audio::View<const float> input,
                        audio::View<float> output, base::Frames frames, base::SamplePosition position, double sampleRate,
                        StatsAccumulator& stats) noexcept {
    const std::uint64_t budget = sampleRate > 0.0 ? static_cast<std::uint64_t>(static_cast<double>(frames) * 1.0e9 / sampleRate) : 0;
    audio::clear(output);
    rt::RealtimeScope scope(context, budget);
    // The scope has already read the clock; reusing that reading keeps the start gap free of a
    // second clock read per callback. Clearing the output before it takes a fixed time per block.
    stats.recordStart(scope.startNanos());
    StreamBlock block;
    block.input = input;
    block.output = output;
    block.frames = frames;
    block.position = position;
    block.budgetNanos = budget;
    block.rt = &scope.token();
    client.render(block);
    stats.record(scope.elapsedNanos(), budget, frames);
}

} // namespace keel::devices::detail
