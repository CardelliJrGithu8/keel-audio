#pragma once

#include <keel/base/roles.hpp>
#include <keel/base/types.hpp>
#include <keel/dsp/envelope.hpp>
#include <keel/dsp/envelope_lanes.hpp>
#include <keel/events/stream.hpp>
#include <keel/mod/detail/mod_kernels.hpp>
#include <keel/mod/matrix.hpp>
#include <keel/mod/voice_slot.hpp>
#include <keel/params/modulation_input.hpp>
#include <keel/params/pipeline.hpp>
#include <keel/rt/generation.hpp>
#include <keel/rt/handoff.hpp>

#include <atomic>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <vector>

// The realtime side of the modulation engine (docs/MODULATION.md §3). The Runtime owns the
// source states (global, and per voice for per-voice sources), evaluates the active Plan at every
// control tick from the parameter pipeline's tick callback, writes global sums into the
// pipeline's ModulationInput and keeps per-voice sums for the voice engine. Plans arrive through
// a Handoff adopted at block boundaries (beginBlock/endBlock), like graph plans.
//
// Determinism (RS-12b): sample-and-hold sources are functions of the absolute tick position;
// global LFOs of the position and of the rate at each tick (a rate in hertz through a phase anchor
// that moves at the tick where the rate changes, a tempo-synced rate in closed form, position ×
// tempo); per-voice LFOs of the ticks since the note started, or of the position like a global
// one; envelopes of the tick sequence; per-note random values of the note's sequence number. So
// the values do not depend on how the host partitions blocks as long as rate and tempo changes
// reach the runtime at ticks that do not depend on it either - which a rate changed by a plan
// adopted at a block start, or a tempo set per block, does not guarantee (docs/MODULATION.md §2),
// and a live rate set from the tick callback (setLfoRate) does.
//
// Batches (M32): per-voice envelope sources keep their state as dsp::AdsrLanes and tick eight
// voices per vector, and per-voice destinations sum their terms eight voices at a time, through
// kernels compiled per instruction-set target (detail/mod_kernels.hpp). The scalar path stays as
// the reference edition (setBatching) and the two agree bit for bit, so the batching changes
// who computes a voice, never its values.
//
// Threads: construction, publish, reclaim, setBatching and useKernels on Control; beginBlock, tick,
// noteOn, noteOff, controller, setEnvelopeTimes, the live LFO settings (setLfoRate, setLfoShape,
// setLfoSync, clearLfo), endBlock and the value queries on the realtime thread. setTempo and setMacro on either: products call them on the realtime thread (setTempo from
// the host's transport in prepareBlock, setMacro from modulate() for macros that are host
// parameters), and each is safe there because it is a bounds check, a clamp and one relaxed store to
// an atomic that each tick loads once. Neither carries a tick stamp, so a value applies from the
// first tick after the call. (setMacro was documented Control-only until 2026-10-06, while
// EARTHQUAKE called it from modulate() and held the claim with its render tests' realtime guard -
// their ask of 2026-09-20; the call was right and the annotation was not.)

namespace keel::mod {

struct RuntimeConfig {
    double sampleRate = 48000.0;
    base::Frames controlInterval = 32;
    std::uint32_t maxVoices = 16;    ///< at most kMaxVoices
    std::uint32_t paramCount = 0;    ///< the product's table size
    std::uint64_t seed = 0x6B65656Cu; ///< base seed for random sources
};

class Runtime {
public:
    Runtime(const base::NonRealtime& nrt, const RuntimeConfig& config);
    ~Runtime();
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    [[nodiscard]] const RuntimeConfig& config() const noexcept { return config_; }

    // ---- Control ----------------------------------------------------------------------------------
    /// Hands a compiled plan to the realtime thread; adopted at the next beginBlock(). Returns a
    /// plan that was still pending and is replaced.
    [[nodiscard]] std::unique_ptr<Plan> publish(std::unique_ptr<Plan> plan) noexcept;
    /// Frees plans the realtime thread has finished with. Call from the Control thread's idle work.
    std::uint32_t reclaim() noexcept;
    /// Either thread (see Threads above): a bounds check, a clamp and one relaxed store.
    void setMacro(std::uint32_t index, float value) noexcept KEEL_RT;
    [[nodiscard]] float macro(std::uint32_t index) const noexcept;
    void setTempo(double bpm) noexcept;
    [[nodiscard]] std::uint64_t adoptions() const noexcept { return handoff_.adoptions(); }
    /// Whether ticks run the per-target kernels (the default) or the scalar reference edition.
    /// Control-side, between blocks.
    void setBatching(bool batching) noexcept { batching_ = batching; }
    [[nodiscard]] bool batching() const noexcept { return batching_; }
    /// The kernels of one target, for tests that hold the targets to the scalar path.
    void useKernels(simd::Target target) noexcept { kernels_ = &detail::modKernels(target); }
    [[nodiscard]] const char* kernelName() const noexcept { return kernels_->name; }

    // ---- Realtime ----------------------------------------------------------------------------------
    /// Adopts a pending plan. Once per block, before the pipeline renders.
    void beginBlock() noexcept;
    void endBlock() noexcept;
    [[nodiscard]] const Plan* plan() const noexcept { return plan_; }
    /// Returns the runtime to what a fresh runtime holds once it has adopted the same plan, so a
    /// model's reset() renders what a fresh instance renders (docs/REALTIME_SAFETY.md RS-9):
    /// - every envelope, MSEG, follower and sample-and-hold at rest, and no voice held;
    /// - no pending note gates, releases or controller changes;
    /// - the smoothed terms, source values and sums at zero, and the follower feeds dropped;
    /// - controllers at their defaults (pitch bend centred). A controller is played state, like a
    ///   held note, not a parameter; a host sends it again.
    ///
    /// Kept: the plan, macros, tempo, envelope times, live LFO settings, follower coefficients, the
    /// kernels, the moved-controller record that MIDI learn reads and the controllersLandedEarly()
    /// count. Call it from the model's reset().
    void reset() noexcept KEEL_RT;

    /// A voice started: per-voice envelopes gate on at the first tick at or after the slot's
    /// startTick (so a note starting late in a block does not age its envelope early), per-voice
    /// LFOs restart, the note's random value is drawn. `voice` < maxVoices.
    void noteOn(std::uint32_t voice, const VoiceSlot& slot) noexcept;
    /// The voice's note was released: per-voice envelopes gate off at `releaseTick` (the tick of
    /// the note off, so a note shorter than a block still sounds for its ticks), or at once when
    /// no tick is given.
    void noteOff(std::uint32_t voice, std::int64_t releaseTick = kImmediate) noexcept;
    static constexpr std::int64_t kImmediate = std::numeric_limits<std::int64_t>::min();
    /// A controller value (0..1; pitch bend 0.5 centred) for Controller sources, applied at the
    /// first tick at or after `atTick` (so the value a tick sees does not depend on the block
    /// plan), or at once when no tick is given. Stamped changes wait in arrival order and land in
    /// that order when their tick comes, so a controller always ends on the last value sent.
    ///
    /// A change due at the same tick as the newest waiting changes replaces this controller's
    /// entry among them, if it has one: that entry is the controller's latest, and both would land
    /// in the same tick, so the replacement lands exactly what the two would have. Only that tail
    /// run is searched, never an older entry with the same tick: stamps 5, 3, 5 carrying 0.9, 0.2,
    /// 0.1 must end at 0.1, and overwriting the first 5 would end them at 0.2.
    ///
    /// When the queue is full the OLDEST waiting change lands at once, before the new one is
    /// queued, and controllersLandedEarly() counts it (RS-13). The order in which changes land is
    /// kept, so every controller still ends on the last value sent; only the ticks before the early
    /// change's own tick read it too soon. (The oldest is the one due first whenever stamps arrive
    /// in order, as they do from a frame-ordered event stream; a caller that stamps out of order
    /// and overfills the queue gets arrival order, not tick order, from this fallback.) What it
    /// replaces was worse: the NEW change was written at once and the older queued ones then landed
    /// over it, so the controller ended on a stale value and the first ticks read a future one.
    void controller(std::uint32_t number, float value, std::int64_t atTick = kImmediate) noexcept;
    /// The most events one host block brings: the input stream capacity of the VST3 and CLAP
    /// adapters, events::kBlockEventCapacity, which both adapters take and assert at compile time, so
    /// that an adapter's capacity cannot be raised alone (it was a copy of theirs until 2026-10-06).
    /// The standalone host defaults to fewer.
    static constexpr std::uint32_t kBlockEventCapacity = events::kBlockEventCapacity;
    /// Why this many never fills from one frame-ordered stream, whatever the block plan, as long as
    /// block positions never move backwards between resets (a tick grid that restarts strands what
    /// was stamped on the old one - a limit tick stamping already had, and a separate item): a product
    /// queues a block's controller events before that block's ticks run, stamping each with the
    /// first tick at or after its frame. At that moment the queue holds the block's own changes
    /// (at most kBlockEventCapacity) and whatever earlier blocks left. Every tick lands what is due
    /// (with or without a plan), so what earlier blocks left is stamped after the last tick that
    /// ran and at or before the end of the latest block: on the tick grid that is one tick, the
    /// first at or after that end (a block shorter than a control interval adds to the same tick).
    /// Those changes are the tail run of the queue, so the replacement above keeps them to one per
    /// controller: at most kControllerCount.
    static constexpr std::uint32_t kPendingControllers = kBlockEventCapacity + kControllerCount;
    static_assert(kPendingControllers >= events::kBlockEventCapacity + kControllerCount,
                  "the controller queue holds one block's events and one tail entry per controller");
    /// Stamped changes that landed before their tick because the queue was full (see controller()).
    /// Zero for a product fed by one event stream of at most kBlockEventCapacity events per block.
    /// Survives reset(), like the stream's drop counter. Any thread; a relaxed load.
    [[nodiscard]] std::uint64_t controllersLandedEarly() const noexcept { return landedEarly_.load(std::memory_order_relaxed); }
    /// Live envelope times for an Envelope source (seconds, sustain 0..1), applied to every
    /// voice's state: products expose ADSR parameters this way without recompiling the plan.
    ///
    /// **The realtime thread**, since it writes the voices' envelope state without atomics. It is
    /// realtime-safe - no allocation, no lock, at most three pow() calls in dsp::Adsr::setTimes -
    /// and carries no KEEL_RT only because libm's pow carries no effect attribute, as dsp's closed
    /// forms do not (asked with setMacro by EARTHQUAKE, 2026-09-20).
    ///
    /// **Set them before the tick that gates the note, not after it.** A per-voice envelope gates
    /// inside tick(), at the voice's startTick, and dsp::AdsrLanes::gate fixes that voice's attack
    /// step there and then from the attack time as it stands; a change arriving later re-derives the
    /// shared times but leaves an attack already in flight running on the old step. So a product
    /// that reads its ADSR parameters per block applies them while preparing the block, ahead of the
    /// ticks that block will run. (A Scope::Global envelope gates in noteOn() instead, which moves
    /// the deadline earlier still.)
    ///
    /// SUSTAIN HIDES THIS. Sustain, decay and release are read live on every tick, so a test that
    /// moves all four sees three of them work: it can pass with the attack inert, which is the shape
    /// of the defect rather than an unlucky case (EARTHQUAKE, 2026-09-20, the same tick reading
    /// 0.0136 against the correct 0.0024).
    void setEnvelopeTimes(std::uint32_t source, float attack, float decay, float sustain, float release) noexcept;
    /// Live settings for an Lfo source, over the plan's: products expose an LFO's rate, shape and
    /// sync as host parameters this way without recompiling the plan (EARTHQUAKE's ask,
    /// 2026-09-20). Each call overrides its own setting only, so a product that exposes the rate
    /// leaves the shape to the matrix; clearLfo() returns all three to the plan's.
    ///
    /// **The realtime thread, from the tick callback, before tick()**, with the tick's parameter
    /// value, the way setMacro is called from modulate(): then a setting changes at the tick its
    /// automation lands on, and the values do not depend on the block plan (RS-12b). Set once per
    /// block instead, a change lands at the block's first tick, which the plan moves.
    /// - A rate in hertz changes the speed at that tick and never jumps the phase (the phase
    ///   anchor, docs/MODULATION.md §2); a sample-and-hold keeps its step sequence.
    /// - A shape changes the waveform at that tick, on the same phase.
    /// - Sync puts the phase where the closed form has it, position × tempo / 60 / beats: a synced
    ///   LFO is aligned to the transport, so turning sync on, or changing its beats, re-aligns it
    ///   there and then. Sync off returns to hertz on the closed form, position × rate, which is
    ///   where a fresh runtime has it; an anchor carried out of sync would keep the tempo's
    ///   block-plan dependence for good (backlog row 95).
    ///
    /// The settings stay with their source: through a republished plan, through a plan that moves
    /// the source to another index (by identity, as its phase anchor does), and through reset(), as
    /// envelope times do. A source the next plan does not hold, or holds as another kind, drops
    /// them; settings made before the first plan is adopted apply to the source at that index. A
    /// value the matrix would refuse - a rate below zero or not a number, beats not above zero - is
    /// ignored. KEEL_RT: bounds checks and plain stores into the source's state.
    void setLfoRate(std::uint32_t source, float rateHz) noexcept KEEL_RT;
    void setLfoShape(std::uint32_t source, LfoShape shape) noexcept KEEL_RT;
    void setLfoSync(std::uint32_t source, bool tempoSync, float beats) noexcept KEEL_RT;
    void clearLfo(std::uint32_t source) noexcept KEEL_RT;
    /// The block's audio for a Follower source (mono; the product mixes or picks a channel), given
    /// before the pipeline renders the block, from the product's prepareBlock. A tick sees the
    /// samples up to its frame, endBlock() the rest, so the value at a tick depends on the signal
    /// alone, not on where the host cut the block; feed inputs (a sidechain, the dry signal), not
    /// the product's own output of the previous block, which the block plan shapes. `samples`
    /// must stay valid until endBlock(). A follower not fed in a block keeps its level. A sample that
    /// is not finite counts as silence and a magnitude above 1e6 as 1e6, so no input leaves the
    /// follower's level not a number.
    void feedFollower(std::uint32_t source, std::span<const float> samples) noexcept;

    /// One control tick: evaluates every source and writes the global sums into `out`; per-voice
    /// sums are kept for voiceModulation(). `voices` is the pool's slot table (maxVoices entries).
    void tick(const params::Tick& tick, params::ModulationInput& out, std::span<const VoiceSlot> voices) noexcept;

    /// The per-voice modulation sum for a parameter at the last tick (normalized, or plain for
    /// ModulatePlain parameters); 0 without a per-voice destination.
    [[nodiscard]] float voiceModulation(std::uint32_t param, std::uint32_t voice) const noexcept;
    /// `plain` with the voice's modulation applied through the parameter's mapping and range.
    [[nodiscard]] float applyVoice(const params::Spec& spec, std::uint32_t param, std::uint32_t voice, float plain) const noexcept;
    /// `plain` with a modulation sum applied the way lanes apply theirs: added in the normalized
    /// domain (plain for ModulatePlain parameters) and clamped to the range. For a product that
    /// recorded voiceModulation() at a tick and applies it to the lane's value later.
    ///
    /// It serves the GLOBAL sums the same way, and that is the supported way to read a modulated
    /// value back: keep the tick's params::ModulationInput row and apply it here to
    /// params::Pipeline::value(param), which is the authoritative unmodulated value. Not
    /// Pipeline::final(), which carries modulation but is the lane's value at the END of the block
    /// and so depends on where the host cut it.
    [[nodiscard]] static float applyModulation(const params::Spec& spec, float plain, float modulation) noexcept;
    /// A per-voice source's value at the last tick (an envelope's level, for instance).
    [[nodiscard]] float voiceSource(std::uint32_t source, std::uint32_t voice) const noexcept;
    /// True while a per-voice envelope source has not returned to idle (its release tail).
    [[nodiscard]] bool voiceEnvelopeActive(std::uint32_t source, std::uint32_t voice) const noexcept;
    /// A global source's value at the last tick.
    [[nodiscard]] float sourceValue(std::uint32_t source) const noexcept;
    /// Copies the global source values (in source order) for a visualisation feed.
    std::uint32_t snapshot(std::span<float> out) const noexcept;

    /// The last controller a person actually moved, for MIDI learn: a controller whose value
    /// arrived more than `kMovementThreshold` from the one before it, which is what separates
    /// somebody turning a knob from a host resending a value or a controller resting. `sequence`
    /// counts movements, so a reader can tell a fresh one from the one it already saw, and false
    /// means nothing has moved since the runtime started. Written on the audio thread, read on
    /// Control: one relaxed store and one relaxed load, no lock and nothing to allocate.
    [[nodiscard]] bool movedController(std::uint32_t& number, std::uint64_t& sequence) const noexcept;
    static constexpr float kMovementThreshold = 1.0f / 64.0f;
    [[nodiscard]] std::uint64_t ticks() const noexcept { return ticks_; }

private:
    /// An Lfo's phase anchor, for a rate in hertz (anchoredCycles): the unwrapped cycles are
    /// `cycles` + the time since `position` × the rate. Unset is position 0 with 0 cycles, taking
    /// the rate of the first tick evaluated, which is the closed form position × rate.
    struct PhaseAnchor {
        std::int64_t position = 0; ///< frames, or control ticks since the note's start for a retriggering voice
        double cycles = 0.0;
        double rate = 0.0;
        bool set = false;
    };
    /// An Lfo's live settings (setLfoRate, setLfoShape, setLfoSync), each over the plan's once set.
    /// Kept in the source's global state only, which a per-voice source's voices read.
    struct LfoLive {
        float rateHz = 0.0f;
        float beats = 1.0f;
        LfoShape shape = LfoShape::Sine;
        bool tempoSync = false;
        bool rateSet = false;
        bool shapeSet = false;
        bool syncSet = false;
    };
    /// What an Lfo source plays at a tick: the plan's settings with the live ones over them.
    struct LfoNow {
        LfoShape shape = LfoShape::Sine;
        double rateHz = 0.0;
        bool tempoSync = false;
        double beats = 1.0;
    };
    [[nodiscard]] static LfoNow lfoNow(const SourceSpec& spec, const LfoLive& live) noexcept {
        LfoNow now;
        now.shape = live.shapeSet ? live.shape : spec.shape;
        now.rateHz = static_cast<double>(live.rateSet ? live.rateHz : spec.rateHz);
        now.tempoSync = live.syncSet ? live.tempoSync : spec.tempoSync;
        now.beats = static_cast<double>(live.syncSet ? live.beats : spec.beats);
        return now;
    }
    struct SourceState {
        float value = 0.0f;
        dsp::Adsr envelope{};
        std::int64_t step = -1; ///< sample-and-hold step of the current value
        float held = 0.0f;      ///< per-note random value, or the held sample
        // Mseg
        double msegTime = 0.0;
        float msegLevel = 0.0f;
        float msegFromLevel = 0.0f;        ///< replaces the start level of segment msegFromSegment
        std::int32_t msegFromSegment = -1; ///< a release or a retrigger continues from the current level
        bool msegGate = false;
        bool msegActive = false;
        // Follower
        float detector = 0.0f; ///< the detected amplitude (squared for RMS)
        float attackK = 1.0f;  ///< per-sample coefficients from the times
        float releaseK = 1.0f;
        PhaseAnchor anchor; ///< an Lfo's, for a rate in hertz
        LfoLive live;       ///< an Lfo's live settings: the global state's, for global and per-voice sources alike
    };
    struct FollowerFeed {
        const float* samples = nullptr;
        std::uint32_t frames = 0;
        std::uint32_t consumed = 0;
    };

    void msegGateOn(const SourceSpec& spec, SourceState& state) noexcept;
    void msegGateOff(const SourceSpec& spec, SourceState& state) noexcept;
    [[nodiscard]] float msegTick(const SourceSpec& spec, SourceState& state) noexcept;
    void followerConsume(const SourceSpec& spec, SourceState& state, FollowerFeed& feed, std::uint32_t upTo) noexcept;
    [[nodiscard]] float followerValue(const SourceSpec& spec, const SourceState& state) const noexcept;
    [[nodiscard]] float mathValue(const SourceSpec& spec, std::uint32_t voice, bool perVoice) const noexcept;

    void configureStates(const Plan& plan) noexcept;
    void adoptSources(const Plan& plan) noexcept;
    void adoptSmoothing(const Plan& plan) noexcept;
    [[nodiscard]] float evaluateGlobal(const SourceSpec& spec, std::uint32_t source, SourceState& state, const params::Tick& tick) noexcept;
    [[nodiscard]] float evaluateVoice(const SourceSpec& spec, std::uint32_t source, SourceState& state, const params::Tick& tick,
                                      const VoiceSlot& slot, std::uint32_t voice, double sharedCycles) noexcept;
    [[nodiscard]] float lfoValue(const SourceSpec& spec, LfoShape shape, std::uint32_t source, double cycles) const noexcept;
    /// The unwrapped cycles of a hertz-rate LFO at `at` (frames, or control ticks when `inTicks`):
    /// when `rate` differs from the anchor's, the anchor first moves to `at`, keeping the cycles
    /// run so far, so a rate change changes the speed and never jumps the phase.
    [[nodiscard]] double anchoredCycles(SourceState& state, std::int64_t at, bool inTicks, double rate) const noexcept;
    static void clearAnchor(SourceState& state) noexcept { state.anchor = PhaseAnchor{}; }
    [[nodiscard]] SourceState& voiceState(std::uint32_t source, std::uint32_t voice) noexcept {
        return voiceStates_[static_cast<std::size_t>(source) * stride_ + voice];
    }
    void scalarVoiceSums(const Plan& plan, std::span<const VoiceSlot> voices, std::uint32_t voiceCount) noexcept;
    void batchedVoiceSums(const Plan& plan, std::uint32_t voiceCount) noexcept;

    RuntimeConfig config_;
    rt::GenerationSet generations_;
    rt::Handoff<Plan> handoff_;
    std::int32_t generationSlot_ = -1;
    std::uint64_t generation_ = 0;
    const Plan* plan_ = nullptr;
    std::uint64_t configuredRevision_ = 0;
    // The adopted plan's sources, for adoptSources: which source (Plan::sourceId) and kind each
    // index held, so the next plan's anchors follow their source when the indices move.
    std::uint32_t adoptedIds_[Matrix::kMaxSources] = {};
    SourceKind adoptedKinds_[Matrix::kMaxSources] = {};
    std::uint32_t adoptedSources_ = 0;
    std::vector<PhaseAnchor> anchorCarry_; ///< kMaxSources × (1 + stride): scratch for anchors moving to a new index
    std::vector<LfoLive> liveCarry_;       ///< kMaxSources: scratch for live LFO settings moving to a new index
    std::uint32_t stride_ = 0;               ///< voices per source in the per-voice arrays: maxVoices rounded up to eight
    std::vector<SourceState> globalStates_;  ///< kMaxSources
    std::vector<SourceState> voiceStates_;   ///< kMaxSources × stride
    std::vector<dsp::AdsrLanes<kMaxVoices>> envelopeLanes_; ///< per source: the per-voice envelopes as lanes
    std::vector<float> globalValues_;        ///< per source, last tick
    std::vector<float> voiceValues_;         ///< per source × stride, last tick
    std::vector<float> termSmooth_;          ///< per global term: smoother state
    /// A smoothed global term of the adopted plan, by what it connects: adoptSmoothing carries its
    /// smoother state to the term of the next plan that connects the same.
    struct SmoothKey {
        std::uint32_t param = 0;
        std::uint32_t source = 0; ///< the source's identity (Plan::sourceId), not its index
        SourceKind kind = SourceKind::Lfo;
        std::uint32_t term = 0; ///< its index in that plan's terms
        bool taken = false;     ///< matched already while adopting the next plan
    };
    std::vector<SmoothKey> smoothKeys_;     ///< kMaxConnections: the adopted plan's, in destination order
    std::vector<SmoothKey> smoothKeysNext_; ///< kMaxConnections: scratch for the next plan's, swapped in
    std::vector<float> smoothCarry_;        ///< kMaxConnections: scratch for the states being carried
    std::uint32_t smoothKeyCount_ = 0;
    std::vector<float> voiceSums_;           ///< per voice destination × stride
    std::vector<float> voiceActive_;         ///< per voice (stride): 1 while the slot sounds, for the sum kernel
    std::vector<detail::SumTerm> sumTerms_;  ///< per plan term: the flattened term for the sum kernel
    const detail::ModKernels* kernels_ = &detail::modKernels();
    bool batching_ = true;
    std::vector<std::uint8_t> voiceHasNote_; ///< per voice: random drawn
    std::vector<std::int64_t> voiceGateTick_;    ///< per voice: the tick the envelopes gate on at (kImmediate: none pending)
    std::vector<std::int64_t> voiceReleaseTick_; ///< per voice: the tick the envelopes gate off at (kImmediate: none pending)
    struct PendingController {
        std::int64_t tick;
        std::uint32_t number;
        float value;
    };
    /// The i-th waiting controller change in arrival order (i < pendingControllerCount_).
    [[nodiscard]] PendingController& pendingController(std::uint32_t i) noexcept {
        const std::uint32_t slot = pendingControllerHead_ + i;
        return pendingControllers_[slot < kPendingControllers ? slot : slot - kPendingControllers];
    }
    FollowerFeed feeds_[Matrix::kMaxSources];
    std::atomic<float> macros_[kMacroCount];
    float controllers_[kControllerCount];
    /// The movement counter in the high bits and the controller number in the low eight: one word,
    /// so a reader never sees a number from one movement with the count of another.
    std::atomic<std::uint64_t> moved_{0};
    /// A ring of kPendingControllers entries (allocated at construction), oldest at the head, so
    /// the full-queue fallback lands the oldest without moving the rest.
    std::vector<PendingController> pendingControllers_;
    std::uint32_t pendingControllerHead_ = 0;
    std::uint32_t pendingControllerCount_ = 0;
    std::atomic<std::uint64_t> landedEarly_{0};
    std::atomic<double> tempo_{120.0};
    std::uint32_t heldVoices_ = 0; ///< gates the global envelopes
    std::uint64_t ticks_ = 0;
    double tempoAtTick_ = 120.0;
};

} // namespace keel::mod
