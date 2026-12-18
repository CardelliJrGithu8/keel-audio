#pragma once

#include <keel/base/fixed_vector.hpp>
#include <keel/base/function_ref.hpp>
#include <keel/base/platform.hpp>
#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/params/table.hpp>
#include <keel/rt/mailbox.hpp>
#include <keel/rt/spsc_queue.hpp>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// The authoritative parameter values and the Control side of the pipeline (docs/ARCHITECTURE.md
// §7, ADR-0007).
//
// One plain-domain value per parameter, held in an atomic that two writers share: Control (UI
// edits, preset loads, through this class) and the audio thread (host value events, through
// `Pipeline`). Last write wins. Presets and host state store these values; modulation never
// touches them.
//
// Roles:
//   Control   set / get / gestures / batches / listeners / format / parse / save / load / poll.
//             May allocate (listeners, loadFrom); everything else here is allocation-free.
//   Adapter   drainEdits (or the deprecated popEdit): the single consumer of the edits waiting for
//             the host, on whichever thread the format's host-notification path runs (CLAP: the
//             audio thread's process/flush; the standalone host: its audio callback, or its
//             control thread while no stream runs; VST3: the main thread). Bounded by the table.
//   Audio     reached only through Pipeline (a friend): reads values, writes host values,
//             publishes snapshots.
//
// Edit protocol: every Control edit bumps the parameter's generation and, unless it came from a
// preset, leaves the parameter's latest value for the adapter to report; gestures leave their
// opening and closing. What waits is STATE, one slot per parameter, not a queue of events: values
// set between two drains reach the host as the last of them, and nothing is ever dropped. (A
// 256-event queue that dropped the newest when full lost GestureEnds and final values for good
// once one action edited more than 85 parameters between two drains, 2026-09-30 review, K3.)
// While a gesture is active on a parameter the pipeline ignores host values for it; the VST3
// adapter recognises the host's echoes of the values it reported (formats/vst3, ADR-0007).
//
// Batches: a batch defers publication to the audio thread until the outermost endBatch(), so a
// preset load lands in one block. Publication is a seqlock the audio side reads with one bounded
// attempt (never a retry loop, RS-6).

namespace keel::state {
class Tree;
} // namespace keel::state

namespace keel::params {

class Pipeline;

/// Where a value change came from, as reported to listeners.
enum class EditSource : std::uint8_t { Control, Preset, Host };

struct EditFlags {
    bool doNotRecord = false; ///< internal MIDI mapping: hosts should not write automation
};

/// One event of what Control edited, as ValueStore::drainEdits hands it to the adapter.
struct EditEvent {
    enum class Kind : std::uint8_t { GestureBegin, Value, GestureEnd };
    Kind kind = Kind::Value;
    std::uint32_t param = 0;
    std::uint32_t generation = 0;
    float plain = 0.0f;
    bool doNotRecord = false;
};

/// Latest-wins picture of the audio side for the UI. `values` are the authoritative values the
/// audio thread saw at the end of the block, `finals` the last lane values (smoothed, modulated).
/// `block` is the pipeline's block index (Pipeline::blockIndex) when it was published. A flush, and a
/// zero-frame block, publish the values they applied beside the previous block's finals and index:
/// they render nothing, so no block starts. It counts audio blocks, not publications - two snapshots
/// may carry one index - and poll() goes by the mailbox's freshness, never by it.
struct Snapshot {
    base::FixedVector<float, kMaxParams> values;
    base::FixedVector<float, kMaxParams> finals;
    std::uint64_t block = 0;
};

/// Control-thread notification of a value change.
class Listener {
public:
    Listener() = default;
    virtual ~Listener() = default;
    Listener(const Listener&) = default;
    Listener& operator=(const Listener&) = default;
    Listener(Listener&&) = default;
    Listener& operator=(Listener&&) = default;

    virtual void parameterChanged(std::uint32_t param, float plain, EditSource source) = 0;
    /// A gesture opened or closed on the Control side (a knob taken hold of and let go). The
    /// default does nothing; a listener that collapses a continuous change into one step
    /// overrides it. Host-driven values are not gestures and never arrive here.
    virtual void gestureChanged(std::uint32_t param, bool active) {
        static_cast<void>(param);
        static_cast<void>(active);
    }
};

class ValueStore {
public:
    /// What loadFrom() found. Never fatal: unknown keys are ignored and reported, missing keys
    /// take defaults.
    struct LoadReport {
        std::uint32_t applied = 0;
        std::uint32_t missing = 0;
        std::uint32_t clamped = 0;
        std::uint32_t typeMismatches = 0;
        std::uint32_t kept = 0; ///< parameters the load was told to leave where they were
        /// Physical parameters whose stored value lay outside the device range (spec.hpp,
        /// `Spec::physicalUnit`): refused, not clamped, and given their default instead.
        std::uint32_t refused = 0;
        std::vector<std::string> unknownKeys;
        std::vector<std::string> refusedKeys; ///< the ids of the refused parameters

        void clear();
    };

    /// Sizes every array from the table and stores each parameter's default. The table must
    /// outlive the store.
    ValueStore(const base::NonRealtime& nrt, const Table& table);
    /// Deprecated since 2026-09-30, goes at 0.2 (docs/SDK.md §5): edits wait per parameter now and
    /// are never dropped, so there is no queue to size. `editQueueCapacity` is ignored.
    KEEL_DEPRECATED("edits wait per parameter now and are never dropped, so there is no queue to size: ValueStore(nrt, table)")
    ValueStore(const base::NonRealtime& nrt, const Table& table, std::uint32_t editQueueCapacity);
    ~ValueStore();
    ValueStore(const ValueStore&) = delete;
    ValueStore& operator=(const ValueStore&) = delete;

    [[nodiscard]] const Table& table() const noexcept { return *table_; }
    [[nodiscard]] std::uint32_t size() const noexcept { return count_; }

    // ---- Control role ----------------------------------------------------------------------

    /// Stores a plain value (clamped into range, snapped for a stepped mapping), notifies listeners
    /// and queues an edit event. Precondition: param < size().
    void set(std::uint32_t param, float plain, EditFlags flags = {});
    void setNormalized(std::uint32_t param, float normalized, EditFlags flags = {});
    /// A value the host delivered on the Control thread (a parameter flush before the pipeline
    /// exists): stored and reported to listeners as EditSource::Host, never queued back to the host.
    void setFromHost(std::uint32_t param, float plain);

    /// The value as Control sees it: the last value set here, or the last host value the audio
    /// thread stored, whichever was written last (an open batch shows its pending values).
    [[nodiscard]] float get(std::uint32_t param) const noexcept;
    [[nodiscard]] float getNormalized(std::uint32_t param) const noexcept;

    /// Gestures bracket a UI drag: host values for the parameter are ignored while one is active,
    /// and adapters forward begin/end so hosts record automation correctly. Nest by depth.
    void beginGesture(std::uint32_t param, EditFlags flags = {});
    void endGesture(std::uint32_t param, EditFlags flags = {});
    [[nodiscard]] bool gestureActive(std::uint32_t param) const noexcept;

    void beginBatch() noexcept;
    void endBatch() noexcept;
    /// Closes a batch like endBatch() but publishes nothing it holds: every parameter written since
    /// the batch opened goes back to the value the audio side holds - the one it has been hearing,
    /// or host automation that reached it while the batch was open - and listeners are told that
    /// value as EditSource::Preset. A parameter the batch never wrote is not touched, so a value the
    /// host set on it meanwhile stays. processor::Instance uses it when Model::load refuses a state
    /// whose parameters were already written into the batch. The store cannot tell which level of
    /// a nested batch wrote a value, so cancelling an inner one drops the enclosing batch's writes
    /// too. An edit set() queued to the host inside the batch is not withdrawn: the host keeps
    /// the value it was sent until it sends one back. Unbalanced: ignored, like endBatch().
    void cancelBatch();
    [[nodiscard]] bool inBatch() const noexcept { return batchDepth_ > 0; }
    /// Marks the open batch as a load: when its endBatch() publishes, the count of loads the audio
    /// side reads (Pipeline::loads(), processor::Block::loads) goes up by one, in the same seqlock
    /// write as the batch's values, so the audio side sees the new count in exactly the block that
    /// first carries those values. cancelBatch() publishes no values and does not count. Outside a
    /// batch it does nothing. processor::Instance marks every load (A Moment In Time's ask, 2026-09-25).
    void markLoad() noexcept;
    /// Control: how many loads have been published.
    [[nodiscard]] std::uint32_t loadsPublished() const noexcept { return loads_.load(std::memory_order_relaxed); }

    /// Every parameter back to its default, as one batch, reported as EditSource::Preset - except a
    /// parameter whose flags meet `keep`, which stays where it is.
    void resetToDefaults(std::uint32_t keep = 0);

    void addListener(Listener* listener);
    void removeListener(Listener* listener);

    std::size_t format(std::uint32_t param, float plain, char* out, std::size_t cap) const noexcept;
    [[nodiscard]] bool parse(std::uint32_t param, const char* text, float& plainOut) const noexcept;

    /// Writes every value as a double keyed by id text, except a parameter whose flags meet
    /// `leaveOut`. Existing keys in `out` are replaced.
    void saveTo(state::Tree& out, std::uint32_t leaveOut = 0) const;

    /// Reads what saveTo() wrote, as one batch: present numeric keys are clamped and snapped into
    /// the current range, absent or non-numeric ones take the default, unknown keys are listed.
    /// A parameter whose flags meet `keep` is left exactly where it is - not read even when the
    /// tree carries it, not defaulted when it does not - and counted in LoadReport::kept. Doing
    /// that inside the batch, rather than restoring the value afterwards, is what keeps the audio
    /// thread from ever seeing it change: by the time anything else could put it back, the change
    /// has been published and heard (processor::Instance passes NotInPresets and BypassParameter
    /// for a preset).
    base::Status loadFrom(const state::Tree& in, LoadReport* report = nullptr, std::uint32_t keep = 0);

    /// loadFrom() for taking a step back or forward (processor::Instance::loadStep, docs/UNDO.md §3):
    /// a parameter that `other` holds at the same stored value as `in`, or that neither holds, is
    /// left where it is and counted in LoadReport::kept, because the step did not change it. What
    /// the host set since the step - a bypass above all - then stays where the host put it.
    base::Status loadChanged(const state::Tree& in, const state::Tree& other, LoadReport* report = nullptr,
                             std::uint32_t keep = 0);

    /// Consumes the newest snapshot (if any) and notifies listeners of every value that changed
    /// without a Control edit, i.e. host automation, as EditSource::Host. Returns true when a new
    /// snapshot was consumed. processor::Instance publishes one after every block and flush
    /// (Pipeline::publishSnapshot), so polling at an editor's rate hears each parameter's target as
    /// the newest block or flush left it: once per poll, however many points came between two polls
    /// (the mailbox keeps only the newest snapshot, RS-4). A point held for the next tick reaches
    /// get() at the end of its block and is heard after the next block or flush - or never, when
    /// Control writes the parameter in between: the newer value wins (ADR-0007, 2026-11-13). A value
    /// that equals the last one heard, a parameter inside an open batch or under a gesture, and a
    /// snapshot older than a later write are passed over.
    bool poll();

    /// Newest snapshot, or the previous one when nothing new arrived.
    [[nodiscard]] const Snapshot& latestSnapshot() noexcept { return snapshots_.latest(); }
    [[nodiscard]] bool hasNewSnapshot() const noexcept { return snapshots_.hasNew(); }

    // ---- Adapter role ----------------------------------------------------------------------

    /// Hands what Control edited since the last drain to `sink`, parameter by parameter in table
    /// order: a GestureBegin when a gesture opened that has not been reported, the latest Value
    /// when one was set, and a GestureEnd once every gesture on the parameter has closed - so every
    /// End matches a Begin the sink took. Coalesced per parameter: values set between two drains
    /// arrive as the last of them, gestures opened and closed between two drains as one Begin/End
    /// pair around it. Nothing is dropped. `sink` returns false when it cannot take an event (a
    /// CLAP host's full output queue): the rest of that parameter waits for the next drain, and
    /// refusedEdits() counts the refusal (RS-13). Bounded by the table, not by how fast Control
    /// edits: kMaxParams / 64 word exchanges and at most three events per parameter. No allocation,
    /// no lock. Single consumer (the adapter); returns the number of events the sink took.
    std::uint32_t drainEdits(base::FunctionRef<bool(const EditEvent&)> sink) noexcept;
    /// Parameters with something waiting for drainEdits (one more while the deprecated popEdit
    /// holds the rest of a parameter's events).
    [[nodiscard]] std::uint32_t pendingEdits() const noexcept;
    /// Events a sink refused (each waited for a later drain), since construction.
    [[nodiscard]] std::uint64_t refusedEdits() const noexcept { return refusedEdits_.load(std::memory_order_relaxed); }

    /// Deprecated since 2026-09-30, goes at 0.2 (docs/SDK.md §5): the queue it popped is gone.
    /// Takes the events drainEdits would hand over one at a time, a parameter's events in their
    /// order, and false once nothing waits. Nothing is dropped. A drainEdits after it hands over
    /// what it had begun first. Single consumer, like drainEdits; the two must not run at once.
    KEEL_DEPRECATED("edits wait per parameter now: drainEdits(sink) hands them over, the sink returning true for each event it takes")
    [[nodiscard]] bool popEdit(EditEvent& out) noexcept;
    /// Deprecated since 2026-09-30, goes at 0.2 (docs/SDK.md §5): an edit is never dropped now, so
    /// this is always 0. refusedEdits() counts the events a sink put off for a later drain.
    KEEL_DEPRECATED("an edit is never dropped now, so this is always 0; refusedEdits() counts the events a sink put off for a later drain")
    [[nodiscard]] std::uint64_t droppedEdits() const noexcept { return 0; }

    /// Current edit generation of a parameter (bumped by every Control edit).
    [[nodiscard]] std::uint32_t generation(std::uint32_t param) const noexcept;

private:
    friend class Pipeline;

    void publishBegin() noexcept;
    void publishEnd() noexcept;
    void store(std::uint32_t param, float plain, EditSource source, EditFlags flags, bool queue);
    /// loadFrom() and loadChanged(): `unchanged` is null for a plain load.
    base::Status load(const state::Tree& in, const state::Tree* unchanged, LoadReport* report, std::uint32_t keep);
    void notify(std::uint32_t param, float plain, EditSource source);
    void notifyGesture(std::uint32_t param, bool active);
    bool notifyingGesture_ = false;
    /// Marks a parameter as having something for drainEdits (Control; release).
    void markOutgoing(std::uint32_t param) noexcept;
    /// drainEdits for one parameter; false when the sink refused an event.
    bool drainParameter(std::uint32_t param, base::FunctionRef<bool(const EditEvent&)> sink, std::uint32_t& taken) noexcept;

    // --- audio-side entry points (Pipeline) ---
    /// One bounded seqlock attempt to copy every value into `out`, and the published load count into
    /// `loads`; false (and neither written) when nothing changed or a publish was in flight.
    bool copyValuesIfChanged(float* out, std::uint32_t& lastSequence, std::uint32_t& loads) const noexcept;
    void storeFromAudio(std::uint32_t param, float plain) noexcept {
        values_[param].store(plain, std::memory_order_relaxed);
    }
    [[nodiscard]] bool gestureActiveFromAudio(std::uint32_t param) const noexcept {
        return gestureDepth_[param].load(std::memory_order_relaxed) != 0;
    }
    void publishSnapshot(const Snapshot& snapshot) noexcept { snapshots_.publish(snapshot); }

    const Table* table_ = nullptr;
    std::uint32_t count_ = 0;

    // --- shared ---
    std::unique_ptr<std::atomic<float>[]> values_;
    std::unique_ptr<std::atomic<std::uint32_t>[]> gestureDepth_;
    std::unique_ptr<std::atomic<std::uint32_t>[]> generation_;
    /// Seqlock generation for batch publication: even is stable, odd means a publish is in flight.
    std::atomic<std::uint32_t> sequence_{0};
    /// Loads published (markLoad), written inside the seqlock with the values it counts.
    std::atomic<std::uint32_t> loads_{0};

    // --- Control-owned ---
    std::vector<float> pending_;              ///< value as Control last wrote it
    std::vector<std::uint8_t> pendingDirty_;  ///< written inside the open batch, not yet published (cancelBatch: 2 = restored, listeners not yet told)
    std::vector<float> lastSeen_;             ///< value last reported to listeners (any source)
    std::vector<Listener*> listeners_;
    int batchDepth_ = 0;
    bool loadMarked_ = false; ///< the open batch is a load (markLoad)
    bool notifying_ = false;

    // --- Control -> adapter: what waits for drainEdits, one slot per parameter ---
    /// Control writes a slot and then sets the parameter's bit in outgoingDirty_ (release); the
    /// adapter clears a word of bits (acquire) and then takes each slot it names. A write that lands
    /// after the clear sets the bit again, so it is taken by the next drain and never lost.
    struct Outgoing {
        std::atomic<float> plain{0.0f};           ///< the latest Control value
        std::atomic<std::uint32_t> generation{0}; ///< and its generation
        std::atomic<std::uint32_t> flags{0};      ///< kOutgoingValue | kOutgoingDoNotRecord, taken by the drain
        std::atomic<std::uint32_t> begins{0};     ///< gestures begun, ever
        std::atomic<std::uint32_t> ends{0};       ///< gestures ended, ever (never more than begins)
    };
    static constexpr std::uint32_t kOutgoingValue = 1u;
    static constexpr std::uint32_t kOutgoingDoNotRecord = 2u;
    static constexpr std::uint32_t kOutgoingWords = kMaxParams / 64u;
    std::unique_ptr<Outgoing[]> outgoing_;
    std::atomic<std::uint64_t> outgoingDirty_[kOutgoingWords] = {};
    std::atomic<std::uint64_t> refusedEdits_{0};
    // --- adapter-owned: what the single consumer has reported ---
    std::vector<std::uint32_t> beginsReported_; ///< `begins` as last reported or accounted for
    std::vector<std::uint8_t> beginOpen_;       ///< a GestureBegin was reported and its End not yet
    /// The deprecated popEdit's one parameter's worth of events, taken by drainParameter, which
    /// produces at most three; goes at 0.2 with popEdit.
    std::array<EditEvent, 3> popped_{};
    std::uint32_t poppedCount_ = 0;
    std::uint32_t poppedNext_ = 0;
    std::atomic<std::uint32_t> poppedLeft_{0}; ///< poppedCount_ - poppedNext_, for pendingEdits()

    // --- audio -> Control ---
    rt::Mailbox<Snapshot> snapshots_;
};

} // namespace keel::params
