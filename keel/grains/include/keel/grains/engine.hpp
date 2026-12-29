#pragma once

#include <keel/audio/view.hpp>
#include <keel/base/fixed_vector.hpp>
#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/base/types.hpp>
#include <keel/dsp/window.hpp>
#include <keel/grains/config.hpp>
#include <keel/grains/pool.hpp>
#include <keel/grains/renderer.hpp>
#include <keel/grains/scheduler.hpp>
#include <keel/grains/source.hpp>
#include <keel/rt/mailbox.hpp>
#include <keel/rt/task_set.hpp>

#include <cstdint>
#include <memory>
#include <vector>

// The grain engine (docs/GRAINS.md §5): the pool, the scheduler and the renderer composed
// behind one block loop. process() walks the block on the control grid and does, per segment:
// latch the tick's controls, dispatch the segment's gate and trigger events, harvest the slots
// whose grains have died, generate the segment's births, render, apply the output gain ramp
// positioned against the control period. Nothing reads a segment boundary as a property of
// the timeline, so a render is the same under every block plan.
//
// Sample-accurate births: a grain is born at an absolute frame (GrainParams::birthFrame) and the
// renderer starts it at that frame of the segment that holds it, silent before it, so a segment
// renders once per partition however many births it holds (until M21 the engine split the
// segment at every birth, which at thousands of grains cost more than the rendering).
// Known limit, inherited from Substrate and measured there: a birth that STEALS a slot kills the
// victim at the segment start, so a stolen grain's tail can differ between block plans; every
// scheduling decision stays plan-invariant and nothing else can differ.
//
// Workers: when process() is given an rt::WorkerSource, the renderer's partitions run as tasks
// of an rt::TaskSet through an rt::Executor (docs/MULTICORE.md) and the accumulators are
// reduced in partition order, so the output is bit-identical for any worker count. A segment whose
// job is abandoned renders silence (the M10 rule), and a participant may still be inside one of its
// partitions: the pool, the accumulators and the job's copy of the source views are the job's until
// its last participant leaves, and a partition stops at its next grain or batch once the job is
// given up. Until then every segment is silent and touches none of them (the schedules advance over
// it, spawning nothing); the first segment after that takes the pool back, retiring every grain that
// missed frames, and the cloud goes on. A segment the executor skips while no task runs (a completed
// job's participant on its way out) renders on the audio thread (docs/GRAINS.md §5).
//
// Sources are views the product sets per block through sources(); the seed through setSeed().
// prepare()/release() allocate; everything else is realtime-safe.

namespace keel::grains {

/// What a UI is shown about the cloud, published through an rt::Mailbox. Decimated rather
/// than truncated: with more than kMaxGrains alive the list holds every n-th active grain.
struct GrainSnapshot {
    static constexpr std::uint32_t kMaxGrains = 512;
    struct G {
        float position01 = 0.0f; ///< read position as a fraction of the source length
        float age01 = 0.0f;      ///< window phase: 0 at birth, 1 at death
        float pan = 0.0f;
        float amp = 0.0f;        ///< current window value times amplitude
        std::uint8_t stream = 0;
    };
    std::int64_t tickIndex = 0;
    std::uint32_t activeGrains = 0;
    std::uint32_t spawnedThisTick = 0;
    std::uint32_t stolenThisTick = 0;
    base::FixedVector<G, kMaxGrains> grains{};
};

class GrainEngine {
public:
    static constexpr float kMaxOutputGain = Renderer::kMaxAmplitude;
    static constexpr std::uint32_t kMaxPendingEvents = 4096;

    /// What the engine did about jobs that did not complete (docs/GRAINS.md §5); the executor
    /// counts the jobs themselves. Zeroed by prepare().
    struct Stats {
        std::uint64_t heldSegments = 0;  ///< silent: a late job still held the pool, nothing spawned
        std::uint64_t reclaims = 0;      ///< the pool taken back after a late job let go
        std::uint64_t retiredGrains = 0; ///< grains retired at a reclaim for having missed frames
    };

    explicit GrainEngine(const Config& config);
    ~GrainEngine();
    GrainEngine(const GrainEngine&) = delete;
    GrainEngine& operator=(const GrainEngine&) = delete;

    /// Allocates the pool, the scheduler, the renderer, the window bank and the per-tick
    /// scratch. The output width is min(Config::outputChannels, outputChannels). Non-realtime.
    /// Busy, changing nothing, while a worker may still touch a job of this engine.
    [[nodiscard]] base::Status prepare(const base::NonRealtime& nrt, double sampleRate, base::Frames maxFrames,
                                       base::Frames controlPeriod, std::uint32_t outputChannels);
    /// Frees every grain, silences every lane, drops queued events and the source views, and
    /// returns the controls to their defaults. Keeps every allocation. Realtime-safe. A late
    /// job's grains are freed when it lets go (docs/GRAINS.md §5).
    void reset() noexcept;
    /// Frees everything prepare() allocated: only once jobInFlight() is false (asserted in Guarded
    /// builds, before anything is freed).
    void release() noexcept;

    /// Renders one block at absolute `position`. `workers` and `rt` may be null (serial).
    void process(audio::View<float> output, base::SamplePosition position, rt::WorkerSource* workers = nullptr,
                 rt::Realtime* rt = nullptr, std::uint64_t budgetNanos = 0) noexcept;

    /// The source slots: set the views for the block before process(). Realtime-safe.
    [[nodiscard]] SourceViews& sources() noexcept { return sources_; }
    [[nodiscard]] const SourceViews& sources() const noexcept { return sources_; }
    void setSeed(std::uint64_t seed) noexcept { scheduler_.setSeed(seed); }
    [[nodiscard]] std::uint64_t seed() const noexcept { return scheduler_.seed(); }

    /// Latched: pushed into the scheduler and the gain ramp at the next control tick.
    void setControls(const Controls& controls) noexcept { controls_ = controls; }
    [[nodiscard]] const Controls& controls() const noexcept { return controls_; }
    void setStreamControls(std::uint32_t stream, const StreamControls& controls) noexcept;
    [[nodiscard]] const StreamControls& streamControls(std::uint32_t stream) const noexcept;
    void setStreamRandomId(std::uint32_t stream, std::uint32_t id) noexcept { scheduler_.setStreamRandomId(stream, id); }

    /// Queues one extra grain birth at `offset` frames into the NEXT process() call's block.
    /// Offsets must be queued in non-decreasing order per lane; queued events survive an empty
    /// call and are dropped after any call that rendered frames.
    void triggerGrain(std::uint32_t stream, base::Frames offset) noexcept;
    /// Opens or closes a lane's gate at an exact frame of the next process() call's block.
    void triggerStreamGate(std::uint32_t stream, bool on, base::Frames offset) noexcept;
    [[nodiscard]] std::uint32_t droppedEvents() const noexcept { return droppedEvents_; }

    [[nodiscard]] std::uint32_t activeGrains() const noexcept { return pool_.activeCount(); }
    /// Publishes the current cloud for a UI. Audio thread; realtime-safe. A product decides how
    /// often, because the cadence must not be audible. After a job that did not complete it
    /// publishes nothing until a segment has taken the pool back (the UI keeps the cloud it was
    /// shown last, never grains about to be retired).
    void publishSnapshot() noexcept;
    /// The newest published snapshot (the reader's side of the mailbox).
    [[nodiscard]] const GrainSnapshot& latestSnapshot() noexcept { return snapshot_.latest(); }

    [[nodiscard]] const Config& config() const noexcept { return config_; }
    [[nodiscard]] bool isPrepared() const noexcept { return prepared_; }
    [[nodiscard]] std::uint32_t maxStreams() const noexcept { return static_cast<std::uint32_t>(streamControls_.size()); }
    [[nodiscard]] const GrainPool& pool() const noexcept { return pool_; }
    [[nodiscard]] const Scheduler& scheduler() const noexcept { return scheduler_; }
    [[nodiscard]] const Renderer& renderer() const noexcept { return renderer_; }
    [[nodiscard]] const rt::Executor& executor() const noexcept { return executor_; }
    [[nodiscard]] const dsp::WindowBank* windows() const noexcept { return windows_.get(); }
    [[nodiscard]] const Stats& stats() const noexcept { return stats_; }
    /// True while a worker may still touch a job of this engine: a participant inside it, or a
    /// worker dispatched to it that has not left (rt::TaskSet::referenced). After process() that
    /// is an abandoned job, or for a moment a completed job's workers on their way out. A late
    /// partition may still read the source views its job was given, so a product keeps the memory
    /// behind its views alive, and releases or destroys the engine, only once this is false. Any
    /// thread.
    [[nodiscard]] bool jobInFlight() const noexcept { return tasks_.referenced(); }

private:
    enum class EventKind : std::uint8_t { Trigger = 0, GateOn = 1, GateOff = 2 };
    struct Event {
        base::Frames offset = 0;
        std::uint32_t stream = 0;
        EventKind kind = EventKind::Trigger;
    };

    void queueEvent(std::uint32_t stream, base::Frames offset, EventKind kind) noexcept;
    void latchTick(std::int64_t tickIndex) noexcept;
    void dispatchEvents(base::Frames segmentStart, base::Frames segmentEnd, base::Frames blockFrames) noexcept;
    void renderSegment(const Segment& segment, base::Frames blockOffset, audio::View<float> blockOutput) noexcept;
    void renderRange(audio::View<float> view, base::Frames frames, base::SamplePosition segmentStart) noexcept;
    void applyOutputGain(audio::View<float> view, base::Frames cellOffset) const noexcept;
    [[nodiscard]] bool reclaim(base::SamplePosition at) noexcept;
    static void runPartitionTask(void* context, std::uint32_t task, std::uint32_t worker, rt::Realtime& rt) noexcept;

    Config config_{};
    Config effective_{};
    double sampleRate_ = 48000.0;
    base::Frames maxFrames_ = 0;
    base::Frames controlPeriod_ = 32;
    GrainPool pool_{};
    Scheduler scheduler_{};
    Renderer renderer_{};
    SourceViews sources_{};
    std::unique_ptr<dsp::WindowBank> windows_;
    Controls controls_{};
    std::vector<StreamControls> streamControls_;
    std::vector<Event> events_;
    std::uint32_t eventCount_ = 0;
    std::uint32_t droppedEvents_ = 0;
    // The output gain ramp, positioned against the control period: the value at absolute frame
    // f of cell k is gainPrev_ + (f - k * P) * gainStep_, so a segment split cannot move it.
    float gainPrev_ = 1.0f;
    float gainTarget_ = 1.0f;
    float gainStep_ = 0.0f;
    float invControlPeriod_ = 1.0f / 32.0f;
    bool gainEstablished_ = false;
    std::int64_t lastTickIndex_ = 0;
    bool prepared_ = false;
    // Worker dispatch (docs/MULTICORE.md): one task per renderer partition, all in one level.
    rt::TaskSet tasks_;
    rt::Executor executor_;
    rt::WorkerSource* workers_ = nullptr;
    rt::Realtime* rt_ = nullptr;
    std::uint64_t budgetNanos_ = 0;
    base::Frames jobFrames_ = 0;               ///< the segment the tasks render
    base::SamplePosition jobSegmentStart_ = 0; ///< its absolute first frame
    SourceViews jobSources_{};                 ///< the views the tasks read: sources_ as the job started
    // After a job that did not complete (docs/GRAINS.md §5): its participants may still hold the
    // pool, the accumulators and the job's fields above until the set is no longer busy.
    bool lateJob_ = false;
    bool clearOnReclaim_ = false; ///< a reset() came meanwhile: the pool is cleared, not harvested
    Stats stats_{};
    rt::Mailbox<GrainSnapshot> snapshot_{};
};

} // namespace keel::grains
