#pragma once

#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/base/types.hpp>
#include <keel/grains/config.hpp>
#include <keel/grains/pool.hpp>
#include <keel/grains/source.hpp>

#include <cstdint>
#include <span>
#include <vector>

// The grain scheduler (docs/GRAINS.md §3): what decides WHEN a grain is born, WHERE in its
// source it reads and WHAT it sounds like. It allocates and frees the pool's slots (the engine
// also frees the grains a job that did not complete left behind), and it runs on the audio thread
// between segments.
//
// Everything it emits is a pure function of (seed, stream id, the stream's birth counter,
// absolute frame positions, the controls), so the same input produces the same grains
// regardless of how the host cut the block or how many workers render them:
//
//   * ABSOLUTE PHASE. A stream's trigger schedule is an absolute frame position, never an offset
//     into "this block"; tick() emits the births whose absolute frame falls inside the segment,
//     so splitting a control period into segments emits the same births at the same frames.
//   * DERIVED RANDOMNESS. Every random quantity comes from dsp::Rng::derive with a frozen
//     `purpose` per field (RandomPurpose), so adding a random field cannot move existing grains.
//   * POSITION, NEVER CADENCE. Slots are freed by GrainParams::deathFrame on the control grid
//     (harvest()), and the Quietest steal policy derives a grain's window phase from the birth
//     frame being placed, not from the pool's age, which only advances at segment boundaries.
//
// Call order once per segment of the block (every grid segment, not only tick-aligned ones):
// set the tick's stream controls when the segment begins a tick; queue the segment's gate and
// trigger events; harvest(pool, segment.position); tick(segment, controls, sources, pool);
// then render. Ported from Substrate's scheduler (ADR-0017).

namespace keel::grains {

/// The `purpose` axis of dsp::Rng::derive(seed, stream, sequence, purpose). FROZEN: these values
/// are part of the sound of every preset. New random fields take the next free value.
enum class RandomPurpose : std::uint32_t {
    Position = 0,      ///< spray, and the uniform draw of RandomInRegion
    Size = 1,          ///< sizeRandom
    Pitch = 2,         ///< pitchRandomSemitones
    WindowShape = 3,   ///< windowShapeRandom
    Gain = 4,          ///< gainRandomDb
    Pan = 5,           ///< panRandom
    Direction = 6,     ///< reverseProbability
    TriggerJitter = 7, ///< the displacement of a birth inside its interval
    Filter = 8,        ///< reserved
    Spectral = 9,      ///< reserved
};
inline constexpr std::uint32_t kFirstFreeRandomPurpose = 10;

/// One segment of the control grid: absolute position, length, and the tick (control period)
/// it lies in. A segment never crosses a control-period boundary.
struct Segment {
    base::SamplePosition position = 0;
    base::Frames length = 0;
    std::int64_t tickIndex = 0;
};

class Scheduler {
public:
    /// One birth emitted by the most recent tick(), in the order the grains were spawned. The
    /// renderer starts every grain at its own frame (GrainParams::birthFrame); this list is for
    /// tests and products that want to see the births.
    struct Birth {
        base::SamplePosition frame = 0; ///< absolute frame of the birth
        std::uint64_t sequence = 0;     ///< the stream's birth counter, the derive() sequence axis
        base::Frames offset = 0;        ///< frame - segment.position
        std::int32_t stream = 0;        ///< lane that produced it
        std::int32_t slot = -1;         ///< pool slot, or -1 when the birth was refused
    };

    /// Sizes every per-stream and per-tick array from the Config. Non-realtime; idempotent.
    [[nodiscard]] base::Status prepare(const base::NonRealtime& nrt, const Config& config, double sampleRate,
                                       base::Frames controlPeriod);
    void release() noexcept;
    /// Silences every lane: phases unarmed, gates open, counters zero, pending events dropped,
    /// controls back to defaults. The per-stream random ids and the seed survive. Realtime-safe.
    void reset() noexcept;

    [[nodiscard]] bool isPrepared() const noexcept { return prepared_; }
    [[nodiscard]] std::uint32_t maxStreams() const noexcept { return numStreams_; }
    [[nodiscard]] std::uint32_t maxBirthsPerStreamPerTick() const noexcept { return maxBirths_; }

    void setSeed(std::uint64_t seed) noexcept { seed_ = seed; }
    [[nodiscard]] std::uint64_t seed() const noexcept { return seed_; }
    void setStreamControls(std::uint32_t stream, const StreamControls& controls) noexcept;
    [[nodiscard]] const StreamControls& streamControls(std::uint32_t stream) const noexcept;
    /// The lane's `stream` axis for derive(); defaults to the lane index.
    void setStreamRandomId(std::uint32_t stream, std::uint32_t id) noexcept;
    [[nodiscard]] std::uint32_t streamRandomId(std::uint32_t stream) const noexcept;

    /// Queues one extra birth at `offset` frames into the segment the next tick() is given.
    /// Honoured in every trigger mode, while the lane is active and its gate open. Offsets are
    /// clamped into the segment and must be queued in non-decreasing order.
    void triggerGrain(std::uint32_t stream, base::Frames offset) noexcept;
    /// Opens or closes the lane's gate at an exact frame of the next tick()'s segment. Opening
    /// re-arms the trigger schedule at that frame, so a note-on spawns its first grain on the
    /// note's own sample; closing stops the generator immediately.
    void triggerStreamGate(std::uint32_t stream, bool on, base::Frames offset) noexcept;
    [[nodiscard]] bool streamGate(std::uint32_t stream) const noexcept;

    /// Emits this segment's births into `pool`. Realtime-safe, allocation-free, bounded.
    void tick(const Segment& segment, const Controls& controls, const SourceViews& sources, GrainPool& pool) noexcept;
    /// Advances every lane over a segment exactly as tick() would - its events and gates, the
    /// trigger schedule, the birth counters - and spawns nothing: the births it would have placed
    /// are counted as dropped, and lastBirths() is empty. For a segment that cannot render, so
    /// that births resume on the absolute grid after it (docs/GRAINS.md §5). Realtime-safe.
    void skip(const Segment& segment) noexcept;
    /// Frees every grain whose death frame has arrived, quantised down to the control grid so
    /// a slot's lifetime is the same under every block plan. Call before tick().
    std::uint32_t harvest(GrainPool& pool, base::SamplePosition frame) noexcept;

    // Diagnostics of the current control period (zeroed when a new tick begins).
    [[nodiscard]] std::uint32_t birthsThisTick() const noexcept { return birthsThisTick_; }
    [[nodiscard]] std::uint32_t stolenThisTick() const noexcept { return stolenThisTick_; }
    [[nodiscard]] std::uint32_t refusedThisTick() const noexcept { return refusedThisTick_; }
    [[nodiscard]] std::uint32_t droppedThisTick() const noexcept { return droppedThisTick_; }
    [[nodiscard]] std::uint32_t streamBirthsThisTick(std::uint32_t stream) const noexcept;
    /// The births of the most recent tick(), ascending by absolute frame (ties by lane).
    [[nodiscard]] std::span<const Birth> lastBirths() const noexcept;
    [[nodiscard]] std::uint64_t streamBirthIndex(std::uint32_t stream) const noexcept;
    [[nodiscard]] base::SamplePosition streamScanOrigin(std::uint32_t stream) const noexcept;
    void setStreamScanOrigin(std::uint32_t stream, base::SamplePosition frame) noexcept;
    [[nodiscard]] double streamNextBirthFrame(std::uint32_t stream) const noexcept;

    static constexpr std::uint32_t kMaxBirthScratch = 1u << 18;
    static constexpr std::uint32_t kGateEventSlack = 16;

private:
    enum class EventKind : std::uint8_t { Trigger = 0, GateOn = 1, GateOff = 2 };
    struct PendingEvent {
        base::Frames offset = 0;
        EventKind kind = EventKind::Trigger;
    };
    struct Request {
        base::SamplePosition frame = 0;
        std::uint64_t sequence = 0;
    };
    struct StreamState {
        StreamControls controls{};
        double nextBase = 0.0;             ///< absolute frame of the next grid point (fractional)
        base::SamplePosition armFrame = 0; ///< where the schedule was armed; the Scan origin
        std::uint64_t birthIndex = 0;      ///< derive() sequence axis, monotone per lane
        std::uint32_t randomId = 0;        ///< derive() stream axis
        std::uint32_t birthsInCell = 0;
        std::uint32_t eventOverflow = 0;
        std::uint32_t pendingCount = 0;
        std::uint32_t requestCount = 0;
        std::uint32_t cursor = 0;
        bool gate = true;
        bool armed = false;
    };

    [[nodiscard]] bool validLane(std::uint32_t index) const noexcept { return index < numStreams_; }
    /// The first half of tick() and skip(): the segment's events and schedules, every lane's
    /// births requested. False when there is nothing to schedule (not prepared, or no frames).
    [[nodiscard]] bool schedule(const Segment& segment) noexcept;
    void beginCell(std::int64_t tickIndex) noexcept;
    void clearPending() noexcept;
    void pushEvent(std::uint32_t index, base::Frames offset, EventKind kind) noexcept;
    void generateStream(std::uint32_t index, base::Frames segmentLength, base::SamplePosition segStart,
                        base::SamplePosition segEnd, base::SamplePosition cellEnd) noexcept;
    void generateAuto(std::uint32_t index, base::SamplePosition from, base::SamplePosition to,
                      base::SamplePosition cellEnd) noexcept;
    bool requestBirth(std::uint32_t index, base::SamplePosition frame) noexcept;
    void skipToCellEnd(StreamState& state, double interval, base::SamplePosition cellEnd) noexcept;
    [[nodiscard]] double intervalFrames(const StreamState& state) const noexcept;
    [[nodiscard]] double jitterOffset(const StreamState& state, double interval) const noexcept;
    [[nodiscard]] bool makeParams(std::uint32_t index, const Request& request, const SourceViews& sources,
                                  GrainParams& out) const noexcept;
    [[nodiscard]] std::int32_t spawnWithSteal(GrainPool& pool, const GrainParams& params, StealPolicy policy,
                                              std::uint32_t limit, base::SamplePosition frame) noexcept;
    [[nodiscard]] static std::int32_t findVictim(const GrainPool& pool, StealPolicy policy,
                                                 base::SamplePosition frame) noexcept;

    std::vector<StreamState> streams_;
    std::vector<PendingEvent> pending_;
    std::vector<Request> requests_;
    std::vector<Birth> births_;
    StreamControls fallbackControls_{};
    double sampleRate_ = 48000.0;
    base::Frames controlPeriod_ = 32;
    std::uint32_t numStreams_ = 0;
    std::uint32_t maxBirths_ = 0;
    std::uint32_t eventsPerStream_ = 0;
    std::uint32_t maxGrains_ = 0;
    std::uint64_t seed_ = 1;
    std::int64_t cellIndex_ = 0;
    bool hasCell_ = false;
    bool prepared_ = false;
    std::uint32_t lastBirthCount_ = 0;
    std::uint32_t birthsThisTick_ = 0;
    std::uint32_t stolenThisTick_ = 0;
    std::uint32_t refusedThisTick_ = 0;
    std::uint32_t droppedThisTick_ = 0;
};

} // namespace keel::grains
