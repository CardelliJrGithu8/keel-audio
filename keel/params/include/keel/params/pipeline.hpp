#pragma once

#include <keel/base/function_ref.hpp>
#include <keel/base/platform.hpp>
#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/dsp/smoother.hpp>
#include <keel/params/automation_inbox.hpp>
#include <keel/params/lane.hpp>
#include <keel/params/modulation_input.hpp>
#include <keel/params/value_store.hpp>

#include <atomic>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

// The audio side of the parameter system: turns values, host points and modulation into one Lane
// per parameter per block (docs/ARCHITECTURE.md §7, ADR-0007).
//
// EVALUATION RULE. Control ticks lie on the absolute grid t = k * controlInterval. At tick t:
//   1. host points with frame <= t (not yet applied) update the value (and the host modulation
//      delta, and per-note override slots);
//   2. the modulation engine fills ModulationInput through the tick callback;
//   3. the smoother advances one step toward the value, and the tick's value is the stepped value
//      with the tick's modulation and host modulation applied. A parameter without smoothing (or
//      with a stepped mapping) lands on it exactly at the tick and holds it for [t, t + interval).
//      A smoothed parameter's lane ramps linearly in the plain domain from where it is at t to the
//      tick's value at t + interval, so no new target, host point or modulation change ever steps
//      it, and its modulation is interpolated across the interval like its value. (Putting the
//      stepped value AT the tick, the rule until 2026-09-30, stepped the lane by (1 - pole) of every
//      change: 0.142 of it for Exponential 20 ms at 48 kHz and interval 32. ADR-0007's amendment.)
//      "Where it is" is the end of the previous tick's run when t follows that tick, and otherwise
//      the lane's last value: an inactive parameter's constant, or where an active one stopped when
//      the host's positions jumped or repeated.
// STEPS LAND AT THEIR OWN FRAME. A host point on a parameter with no smoothing (Smoothing::None, or a
// stepped mapping) that is not PerNote does not wait for the next tick: its lane steps at the point's
// own frame to the value the next tick would give it, with the modulation of the tick before, and
// holds it until that tick evaluates the parameter by rule 3. So a note that starts on the point's
// frame hears the new value. On the grid it heard it only when the frame was a multiple of the
// interval, 1 frame in 32 (Chaos Engine's finding, 2026-10-09). A step needs no later point, so block
// plans still agree. At most kStepsPerBlock steps per parameter per block land so, and any beyond land
// at the tick. A flush is a frame between blocks, so it steps such a parameter there: the next block
// holds the new value from its first frame. A smoothed parameter's points, and every point of a PerNote parameter, land at the
// first tick at or after their frame (ADR-0007, amended 2026-09-30 and 2026-10-09).
// Everything is a function of absolute tick positions, of the values known at those ticks and of
// the frames of the points, so the value stream is bit-identical however the host partitions blocks
// (RS-12b): an unaligned block start continues the previous tick's ramp, a block shorter than the
// interval contains no tick and is a slice of one ramp.
//
// COST. A parameter is active while its smoother moves, while it receives points or modulation,
// and for one block afterwards. Inactive parameters cost nothing per tick: their lane is the
// constant they settled at. Control publications are noticed with one atomic load per block.
//
// Threads: `prepare` and construction on the message thread (allocate); `render` and every
// accessor on the audio thread (allocation-free, lock-free, bounded by the table size and the
// number of ticks in the block).

namespace keel::params {

// GCC and Clang 18 report the deprecated field below from the struct's own implicit copy and move,
// where nobody named it; later Clang does not. Only that location is quiet: a product that sets the field
// is still told.
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif
struct PipelineConfig {
    double sampleRate = 48000.0;
    Frames maxFrames = 512;
    Frames controlInterval = 32;        ///< frames between control ticks, >= 1
    std::uint32_t automationCapacity = 1024; ///< host points per block
    std::uint32_t noteSlots = 64;       ///< per-note override slots (PerNote parameters)
    /// Deprecated since 2026-09-30, goes at 0.2 (docs/SDK.md §5), and ignored: the VST3 adapter
    /// recognises a host's echoes by value and forgets one after a second (formats/vst3, ADR-0007).
    KEEL_DEPRECATED("ignored: the VST3 adapter recognises a host's echoes by value now and forgets one after a second")
    std::uint32_t echoTimeoutBlocks = 8;

    [[nodiscard]] constexpr bool isValid() const noexcept {
        return sampleRate > 0.0 && maxFrames >= 1 && controlInterval >= 1 && noteSlots >= 1;
    }
};
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

/// Passed to the tick callback: the modulation engine evaluates its control-rate sources here.
struct Tick {
    std::int64_t index = 0;     ///< position / controlInterval
    std::int64_t position = 0;  ///< absolute frame of the tick
    Frames frame = 0;           ///< block-relative frame of the tick
};

class Pipeline {
public:
    using TickCallback = base::FunctionRef<void(const Tick&)>;

    /// How many host points per parameter per block step an unsmoothed parameter's lane at their own
    /// frame (EVALUATION RULE above); any beyond land at the tick. prepare() makes room for them only
    /// in the parameters that take steps.
    static constexpr std::uint32_t kStepsPerBlock = 32;

    explicit Pipeline(ValueStore& store);
    ~Pipeline();
    Pipeline(const Pipeline&) = delete;
    Pipeline& operator=(const Pipeline&) = delete;

    /// Allocates storage for `config` and snaps every smoother to the current values. Message
    /// thread, never concurrent with render(). InvalidArgument when the config is malformed.
    base::Status prepare(const base::NonRealtime& nrt, const PipelineConfig& config);

    /// Snaps every value to the current targets and forgets points, modulation and note overrides.
    void reset() noexcept;

    /// Whether the linear ramps run by the exact law (dsp::RampLaw::Exact) or by the summed one every
    /// ramp ran by until 2026-11-12. A product's engine version decides (ADR-0054;
    /// processor::EngineVersions::exactRampsFrom): the Instance sets this when it is configured and
    /// whenever a load changes the version, so a saved sound keeps the law it was made with. Any
    /// thread; the audio thread takes it up at the start of its next block or flush, for every ramp,
    /// one in flight included. It survives prepare() and reset().
    void setExactRamps(bool exact) noexcept { exactRamps_.store(exact, std::memory_order_release); }
    [[nodiscard]] bool exactRamps() const noexcept { return exactRamps_.load(std::memory_order_acquire); }

    [[nodiscard]] const PipelineConfig& config() const noexcept { return config_; }
    [[nodiscard]] const Table& table() const noexcept { return store_->table(); }
    [[nodiscard]] std::uint32_t size() const noexcept { return count_; }
    [[nodiscard]] bool prepared() const noexcept { return prepared_; }

    /// Host points for the coming block; filled by the adapter, consumed and cleared by render()
    /// or flush().
    [[nodiscard]] AutomationInbox& inbox() noexcept { return *inbox_; }
    /// Modulation for the current tick; filled inside the tick callback.
    [[nodiscard]] ModulationInput& modulation() noexcept { return *modulation_; }

    /// Computes the lanes for [blockStart, blockStart + frames). `onTick` runs once per control
    /// tick inside the block, before the parameters are evaluated for that tick.
    ///
    /// ZERO FRAMES. A render of 0 frames runs no tick and is exactly flush(): the inbox's points
    /// land at once and the next block starts from them. A host that delivers automation with a
    /// zero-sample process call therefore loses none of it, whether the adapter calls flush() (as
    /// the VST3 adapter does) or passes the empty block through Instance::process.
    void render(std::int64_t blockStart, Frames frames, TickCallback onTick) noexcept;
    void render(std::int64_t blockStart, Frames frames) noexcept;

    /// Applies at once, without rendering a block, first what the previous block held for its next
    /// tick (points after its last tick) and then every point in the inbox: parameter traffic
    /// delivered while no audio is running (processor flush, or a zero-frame render). That order is
    /// the order the host sent them in, so the newest value wins. The next render() starts from the
    /// updated values.
    void flush() noexcept;

    [[nodiscard]] Lane lane(std::uint32_t param) const noexcept;

    /// How many loads (ValueStore::markLoad) the values in force include: it changes in the block
    /// whose render first takes a load's values from the store, and in no other. Audio role.
    [[nodiscard]] std::uint32_t loads() const noexcept { return loads_; }

    /// Lane for a voice playing `note`: the global lane unless a per-note override addresses the
    /// note, in which case the override's own lane: evaluated at every tick like the global one (its
    /// value or the parameter's, the tick's modulation, host modulation plus the note's), with the
    /// parameter's smoothing rule between ticks, and the same under every block plan.
    [[nodiscard]] Lane noteLane(std::uint32_t param, const NoteScope& note) const noexcept;

    /// Forgets the override slots addressing `note` (call at note end).
    void releaseNote(const NoteScope& note) noexcept;

    /// The authoritative value as the audio thread sees it (plain), and the one to read when the
    /// question is what a parameter IS: host points and host modulation are in it, and modulation
    /// from mod::Runtime is NOT - a lane carries that, this does not.
    [[nodiscard]] float value(std::uint32_t param) const noexcept;
    /// The lane's last value in the current block: modulated, and therefore a function of where the
    /// host cut the block rather than of the parameter alone. The same automation and the same
    /// modulation under two block plans leave different finals (EARTHQUAKE measured 0.000e+00
    /// against 3.41e-01 on one parameter), which is why this belongs in publishSnapshot() and on a
    /// screen and in nothing that has to agree across block plans. To read a modulated value
    /// deterministically, keep the tick's ModulationInput row (or Runtime::voiceModulation) and
    /// apply it to value() with mod::Runtime::applyModulation.
    [[nodiscard]] float final(std::uint32_t param) const noexcept;
    /// True when the lane is not constant or ends at a different value than the previous block.
    [[nodiscard]] bool changed(std::uint32_t param) const noexcept;
    /// Host modulation delta in force (plain).
    [[nodiscard]] float hostModulation(std::uint32_t param) const noexcept;

    [[nodiscard]] Frames frames() const noexcept { return frames_; }
    [[nodiscard]] std::int64_t blockStart() const noexcept { return blockStart_; }
    [[nodiscard]] std::uint64_t blockIndex() const noexcept { return blockIndex_; }
    [[nodiscard]] std::uint32_t activeCount() const noexcept { return static_cast<std::uint32_t>(active_.size()); }

    /// Publishes values and finals to the store's snapshot mailbox, from the thread that renders, for
    /// Control to hear in ValueStore::poll. Data only: no listener runs here. Allocation-free, lock-free,
    /// bounded by the table size.
    ///
    /// WHO CALLS IT. processor::Instance does, once after every block it processes - whatever its model
    /// answers - and once after every flush it runs once configured (ADR-0007, amended 2026-10-03), so a
    /// product built on Instance never calls it, and its adapters never do. A Pipeline used without an
    /// Instance has no such owner: whoever renders it publishes, once after each render() or flush(), on
    /// the thread that renders (the mailbox has one writer), or Control never hears what the host's
    /// points did. A flush publishes the values it applied beside the last block's finals and index
    /// (Snapshot::block): it renders nothing, so it has no finals of its own to give.
    void publishSnapshot() noexcept;

    /// Deprecated since 2026-09-30, goes at 0.2 (docs/SDK.md §5): does nothing. A host's echoes of
    /// the values an adapter reported are recognised by value in the VST3 adapter now (ADR-0007).
    /// This dropped whichever host value came next, whatever its generation, and nothing called it
    /// (the review of that date, K2).
    KEEL_DEPRECATED("does nothing: the VST3 adapter recognises a host's echoes by value now; nothing replaces it")
    void expectEcho(std::uint32_t param, std::uint32_t generation) noexcept {
        static_cast<void>(param);
        static_cast<void>(generation);
    }
    /// Deprecated with expectEcho, goes at 0.2: always false.
    KEEL_DEPRECATED("always false: the VST3 adapter recognises a host's echoes by value now; nothing replaces it")
    [[nodiscard]] bool echoPending(std::uint32_t param) const noexcept {
        static_cast<void>(param);
        return false;
    }

private:
    struct Slot {
        Mapping mapping{};
        std::uint32_t flags = 0;
        Smoothing kind = Smoothing::None; ///< effective kind: None for stepped mappings
        float seconds = 0.0f;
        dsp::ExpSmoother exp{};
        dsp::LinearRamp ramp{};
        float slewStep = 1.0f;     ///< normalized change per tick for Smoothing::Slew
        float slewValue = 0.0f;    ///< Slew state
        float target = 0.0f;       ///< authoritative plain value (audio view)
        float targetN = 0.0f;      ///< normalized target the smoother heads for
        float valueN = 0.0f;       ///< smoothed normalized value stepped at lastTick
        float predictedN = 0.0f;   ///< what the smoother would step to next: equal to targetN once settled
        float hostMod = 0.0f;      ///< plain delta from host modulation
        float lastMod = 0.0f;      ///< internal modulation at the last tick
        float pendingValue = 0.0f;
        float pendingHostMod = 0.0f;
        bool hasPendingValue = false;
        bool hasPendingHostMod = false;
        std::int64_t lastTick = 0;
        bool hasLastTick = false;
        float segFrom = 0.0f;      ///< plain lane value at lastTick
        float segTo = 0.0f;        ///< plain lane value at lastTick + interval: the tick's value
        float lastFinal = 0.0f;    ///< lane value at the end of the previous block
        float constant = 0.0f;     ///< lane constant while inactive
        std::uint32_t runBegin = 0;
        std::uint32_t runCount = 0;
        std::uint32_t runCapacity = 0; ///< tickRuns_, and kStepsPerBlock more when stepsAtFrame
        std::int32_t cursor = AutomationInbox::kNone; ///< next unapplied point in this block
        std::uint32_t steps = 0;   ///< points this block landed at their own frame (kStepsPerBlock at most)
        bool stepsAtFrame = false; ///< unsmoothed and not PerNote: its points step at their own frames
        bool active = false;
        bool touchedThisBlock = false;
        bool changed = false;
        std::uint32_t notes = 0;   ///< override slots in use for this parameter
    };

    /// A per-note override and the lane a voice playing the note reads. The override changes at
    /// control ticks, like the parameter's own value (points after a block's last tick wait for the
    /// next block's first), and its lane is evaluated at every tick by the parameter's rule - so it
    /// is the same under every block plan (2026-09-30; it was one value per block before).
    struct NoteSlot {
        NoteScope note{};
        std::uint32_t param = 0;
        float value = 0.0f;
        float modulation = 0.0f;
        bool hasValue = false;
        bool hasModulation = false;
        bool used = false;
        float pendingValue = 0.0f;      ///< a point after the block's last tick, for the next tick
        float pendingModulation = 0.0f;
        bool hasPendingValue = false;
        bool hasPendingModulation = false;
        std::uint32_t runCount = 0;     ///< runs of the note's lane in this block (noteRuns_)
        float segFrom = 0.0f;           ///< as Slot's, for the note's lane
        float segTo = 0.0f;
        float lastFinal = 0.0f;         ///< the note lane's value at the end of the previous block
        std::int64_t lastTick = 0;
        bool hasLastTick = false;       ///< false until a tick evaluated the note: its lane is the parameter's
    };

    /// Gives every linear ramp the law setExactRamps() last asked for, when that has changed.
    void applyRampLaw() noexcept;
    void configureSlot(Slot& slot) noexcept;
    void snapSlot(Slot& slot) noexcept;
    void setTarget(Slot& slot, float plain) noexcept;
    float advance(Slot& slot) noexcept;
    [[nodiscard]] float predict(const Slot& slot) const noexcept;
    [[nodiscard]] float finalPlain(const Slot& slot, float normalized, float modulation, float hostMod) const noexcept;
    void activate(std::uint32_t param) noexcept;
    void refreshFromStore() noexcept;
    bool applyHostValue(std::uint32_t param, float plain) noexcept;
    void applyPoint(const AutomationPoint& point) noexcept;
    void applyPointsUpTo(Slot& slot, std::uint32_t param, Frames frame) noexcept;
    /// The points before `limit` of a parameter whose points step at their own frames
    /// (Slot::stepsAtFrame, which the caller checks), each landed there by a run of its own.
    void applyStepsBefore(Slot& slot, Frames limit) noexcept;
    void applyPending(Slot& slot, std::uint32_t param) noexcept;
    void beginParamBlock(Slot& slot, std::uint32_t param) noexcept;
    void evaluateTick(Slot& slot, std::uint32_t param, std::int64_t position, Frames frame) noexcept;
    void evaluateNotes(const Slot& slot, std::uint32_t param, std::int64_t position, Frames frame, float modulation,
                       float laneNow) noexcept;
    void finishParamBlock(Slot& slot, std::uint32_t param) noexcept;
    void appendRun(Slot& slot, Frames start, Frames length, float from, float to, Frames phase = 0) noexcept;
    void appendNoteRun(NoteSlot& note, Frames start, Frames length, float from, float to, Frames phase = 0) noexcept;
    [[nodiscard]] std::size_t noteRunBegin(const NoteSlot& note) const noexcept;
    [[nodiscard]] NoteSlot* findNoteSlot(std::uint32_t param, const NoteScope& scope, bool allocate) noexcept;

    ValueStore* store_ = nullptr;
    std::uint32_t count_ = 0;
    PipelineConfig config_{};
    bool prepared_ = false;
    std::atomic<bool> exactRamps_{false}; ///< what was asked (any thread)
    bool exactRampsApplied_ = false;      ///< what the slots' ramps run by (the audio thread; false after prepare())

    std::vector<Slot> slots_;
    std::vector<Run> runs_;
    std::uint32_t tickRuns_ = 0; ///< one run per tick of the longest block and two more: a lane that takes no steps
    std::vector<std::uint32_t> active_;
    std::vector<float> scratch_;
    std::vector<NoteSlot> notes_;
    std::vector<Run> noteRuns_; ///< tickRuns_ per note slot
    std::optional<AutomationInbox> inbox_;
    std::optional<ModulationInput> modulation_;
    Snapshot snapshot_{};

    std::uint32_t lastSequence_ = 0;
    std::uint32_t loads_ = 0; ///< the store's load count, copied with the values it counts
    std::int64_t blockStart_ = 0;
    Frames frames_ = 0;
    std::uint64_t blockIndex_ = 0;
    std::uint32_t ticksThisBlock_ = 0;
};

} // namespace keel::params
