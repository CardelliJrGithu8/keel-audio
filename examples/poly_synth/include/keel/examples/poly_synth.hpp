#pragma once

#include <keel/base/result.hpp>
#include <keel/base/types.hpp>
#include <keel/dsp/filters.hpp>
#include <keel/dsp/oscillator.hpp>
#include <keel/examples/detail/voice_kernels.hpp>
#include <keel/mod/matrix.hpp>
#include <keel/mod/runtime.hpp>
#include <keel/mod/tick_history.hpp>
#include <keel/params/pipeline.hpp>
#include <keel/params/table.hpp>
#include <keel/presets/library.hpp>
#include <keel/processor/model.hpp>
#include <keel/processor/spec.hpp>
#include <keel/rt/task_set.hpp>
#include <keel/voices/pool.hpp>

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

// The polyphonic synthesizer example (docs/MODULATION.md §5): a voice pool with unison, a
// per-voice polyBLEP oscillator into a state-variable low-pass, per-voice amplitude and filter
// envelopes and a global LFO through the modulation matrix, MPE per-note expression, and the
// block hooks products use with the engine. Everything that changes a voice lands on the
// absolute control grid (RS-12b): prepareBlock queues the block's events for their ticks,
// modulate lands them (voices allocate, envelopes gate, expression and controllers apply),
// advances the sources and records what the audio side needs per voice, and process renders
// per control segment from those records. The output of a score never depends on how the host
// cut the blocks. Rendering is chunk-owned (docs/MULTICORE.md §4): the voices are split into
// kChunks tasks, each rendering its voices into its own mix buffers, and the audio thread sums
// the chunks in order, so the workers a host or the standalone app offers (Block::workers) change
// only who renders a chunk, never the samples. A chunk is one voice batch (M28): its eight voices
// are lanes of the oscillator and filter kernels compiled per instruction-set target
// (detail/voice_kernels.hpp), summed into the chunk's mix per frame; the scalar per-voice loop
// stays as the reference edition (setBatching). A block whose chunk job does not complete is
// silent, and a task of that job may still be inside it: the job keeps what its tasks read and
// write (the segment table with the controls staged for its ticks, the tick history and the
// voices) until its last participant leaves, every block until then is silent and touches none of
// it, and the first block after that restarts the voices that missed frames at their next tick
// while the rest play on (docs/MULTICORE.md §4). Ring 7 (product).

namespace keel::examples {

using Frames = base::Frames;

class PolySynth : public processor::ModelBase {
public:
    static constexpr params::Id kWaveformId = params::Id::of("synth.waveform");
    static constexpr params::Id kCutoffId = params::Id::of("synth.cutoff");
    static constexpr params::Id kResonanceId = params::Id::of("synth.resonance");
    static constexpr params::Id kAttackId = params::Id::of("synth.attack");
    static constexpr params::Id kDecayId = params::Id::of("synth.decay");
    static constexpr params::Id kSustainId = params::Id::of("synth.sustain");
    static constexpr params::Id kReleaseId = params::Id::of("synth.release");
    static constexpr params::Id kFilterEnvId = params::Id::of("synth.filterEnv");
    static constexpr params::Id kUnisonId = params::Id::of("synth.unison");
    static constexpr params::Id kDetuneId = params::Id::of("synth.detune");
    static constexpr params::Id kSpreadId = params::Id::of("synth.spread");
    static constexpr params::Id kGainId = params::Id::of("synth.gain");

    static constexpr std::uint32_t kVoices = 32;
    static constexpr std::uint32_t kChunks = 4; ///< voice chunks rendered as tasks (8 voices each)
    static constexpr std::uint32_t kMaxUnison = 4;
    static constexpr Frames kControlInterval = 32;
    /// Matrix source indices of the built-in sources.
    static constexpr std::uint32_t kAmpEnvelope = 0;
    static constexpr std::uint32_t kFilterEnvelope = 1;
    static constexpr std::uint32_t kLfo = 2;
    static constexpr std::uint32_t kVelocity = 3;
    static constexpr std::uint32_t kMseg = 4; ///< a per-voice MSEG for the editor (M31), unconnected by default
    static_assert(kVoices / kChunks == detail::VoiceBatch::kLanes, "a chunk is one batch of lanes");

    /// What the synth did about chunk jobs that did not complete (docs/MULTICORE.md §4); the
    /// executor counts the jobs themselves. Zeroed by configure().
    struct Stats {
        std::uint64_t heldBlocks = 0;      ///< silent: a late job still held the voices
        std::uint64_t reclaims = 0;        ///< the voices taken back after a late job let go
        std::uint64_t restartedVoices = 0; ///< sounding voices that had missed frames, restarted at a reclaim
    };

    PolySynth();

    [[nodiscard]] static const params::Table& table();
    [[nodiscard]] static const processor::Spec& spec();
    /// The factory presets embedded in the library (examples/poly_synth/presets; docs/PRESETS.md).
    [[nodiscard]] static std::span<const presets::FactoryPreset> factoryPresets();

    /// Busy, changing nothing, while jobInFlight(): a worker may still touch what it would free.
    [[nodiscard]] base::Status configure(const processor::Configure& configure);
    /// Releases every voice and resets the modulation. While a late chunk job holds the voices and
    /// the tick history, they are reset when it lets go.
    void reset() noexcept;
    void prepareBlock(processor::Block& block) noexcept;
    void modulate(const params::Tick& tick, params::ModulationInput& input) noexcept;
    [[nodiscard]] processor::ProcessStatus process(processor::Block& block) noexcept;
    void save(state::Tree& tree, processor::StateContext context) const;
    [[nodiscard]] base::Status load(const state::Tree& tree, processor::StateContext context);

    /// The modulation matrix (Control): edit, then commitMatrix() to publish a new plan.
    [[nodiscard]] mod::Matrix& matrix() noexcept { return matrix_; }
    [[nodiscard]] base::Status commitMatrix();
    [[nodiscard]] const voices::Pool& pool() const noexcept { return pool_; }
    [[nodiscard]] const mod::Runtime* runtime() const noexcept { return runtime_.get(); }
    [[nodiscard]] double sampleRate() const noexcept { return sampleRate_; }
    /// The executor's policy and statistics for the chunk tasks.
    [[nodiscard]] const rt::Executor& executor() const noexcept { return executor_; }
    [[nodiscard]] rt::Executor& executor() noexcept { return executor_; }
    [[nodiscard]] const Stats& stats() const noexcept { return stats_; }
    /// True while a worker may still touch a chunk job of this synth: a participant inside it, or
    /// a worker dispatched to it that has not left (rt::TaskSet::referenced). After process() that
    /// is a job that did not complete, or for a moment a completed job's workers on their way out.
    /// configure() refuses meanwhile, and whoever owns the instance destroys it only once this is
    /// false. Any thread.
    [[nodiscard]] bool jobInFlight() const noexcept { return tasks_.referenced(); }
    /// The voice edition: batched (the default; the per-target kernels) or the scalar per-voice
    /// loop, the reference the batches are held to. Control, while no block runs; the next job
    /// renders with it. reset() after a change, since each edition keeps its own oscillator and
    /// filter state.
    void setBatching(bool on) noexcept { batching_ = on; }
    [[nodiscard]] bool batching() const noexcept { return batching_; }

private:
    friend struct PolySynthTesting; ///< poly_synth_test.cpp: the chunk probe, and what a chunk job owns

    /// A chunk task calls it after each check of TaskSet::abandoned() and before it reads the
    /// segment that check let through: the window in which a task the operating system preempts
    /// resumes after its job was given up. Tests hold a task there; null, the default, calls nothing.
    using ChunkProbe = void (*)(void* context, std::uint32_t chunk, std::uint32_t segment) noexcept;

    /// What the audio side reads for a voice at a control tick.
    struct VoiceTick {
        float amplitude = 0.0f; ///< amp envelope × velocity × volume expression, per unison voice
        float hz = 0.0f;
        float cutoffMod = 0.0f; ///< the voice's cutoff modulation sum (normalized)
        float filterEnv = 0.0f; ///< filter envelope level
        float pan = 0.5f;
        std::uint64_t sequence = 0; ///< the note in the slot: a new one restarts the streams
        bool active = false;
    };
    struct Voice {
        dsp::PolyBlepOscillator oscillator;
        dsp::Svf filter;
        std::uint64_t sequence = 0;
        bool sounding = false;
        float amplitude = 0.0f;
        float pan = 0.5f;
    };

    /// The controls a control tick applies to the voices, read from the block's lanes on the audio
    /// thread before the job starts: a task never reads the instance's pipeline, which the next
    /// block renders again.
    struct TickControls {
        dsp::Waveform waveform = dsp::Waveform::Saw;
        float cutoff = 0.0f; ///< plain, before the voice's modulation
        float resonance = 0.0f;
        float filterEnv = 0.0f; ///< octaves at a full filter envelope
    };
    /// A control segment of the block, listed on the audio thread before the chunks render.
    struct SegmentSpan {
        Frames start;
        Frames length;
        bool grid;             ///< it starts at a control tick, where the voices take the tick's record
        TickControls controls; ///< the tick's, when `grid`
    };

    /// The sources a new matrix starts with, in index order; a source added later goes at the end,
    /// because a saved connection names its source by index.
    [[nodiscard]] static std::vector<keel::mod::SourceSpec> defaultSources();
    void buildDefaultMatrix();
    void applyControls() noexcept;
    void recordTick(Frames frame) noexcept;
    void applyTick(const SegmentSpan& segment, std::uint32_t firstVoice, std::uint32_t endVoice) noexcept;
    /// Every voice of both editions from rest, silent.
    void resetVoices() noexcept;
    /// A block while a late job is inside: silent, its ticks recorded into holdRow_.
    void hold() noexcept;
    /// The first block after a late job's last participant left: the voices back.
    void reclaim() noexcept;
    /// Renders a chunk's voices over the block's segments into the chunk's own mix buffers. Reads
    /// and writes only what the job owns (the segment table, the tick history, the chunk's voices,
    /// batch and mix), which the synth leaves alone until the job's last participant is gone, so a
    /// task that outlives its block touches nothing anybody else is using. It checks
    /// TaskSet::abandoned() before it touches anything and before every segment, and stops there.
    void renderChunk(std::uint32_t chunk) noexcept;
    /// True when the chunk rendered every segment of the job; false when it stopped at a check.
    [[nodiscard]] bool renderChunkScalar(std::uint32_t chunk, float* mixL, float* mixR,
                                         Frames frames) noexcept;
    [[nodiscard]] bool renderChunkBatched(std::uint32_t chunk, float* mixL, float* mixR,
                                          Frames frames) noexcept;
    static void renderChunkTask(void* context, std::uint32_t task, std::uint32_t worker, rt::Realtime& rt) noexcept;

    double sampleRate_ = 48000.0;
    base::NonRealtime nrt_;
    mod::Matrix matrix_;
    std::unique_ptr<mod::Runtime> runtime_;
    voices::Pool pool_;
    mod::TickHistory<VoiceTick> history_;
    std::vector<Voice> voices_;
    std::vector<detail::VoiceBatch> batches_;      ///< one per chunk: the lanes of its voices
    const detail::VoiceKernels* kernels_ = nullptr; ///< the block's kernel table (the active target)
    bool batching_ = true;
    std::vector<float> gainDb_;
    std::vector<float> chunkMix_[kChunks][2]; ///< chunk-owned mix buffers, summed in chunk order
    rt::TaskSet tasks_;                       ///< one task per chunk, one level
    rt::Executor executor_;
    std::vector<SegmentSpan> segments_;       ///< the block's segments (listed before the tasks run)
    std::uint32_t segmentCount_ = 0;
    Frames jobFrames_ = 0;
    bool jobBatching_ = true; ///< the edition the job renders: batching_ when it started
    /// Each chunk task sets its own when it rendered every segment of its job.
    bool chunkRendered_[kChunks] = {};
    ChunkProbe chunkProbe_ = nullptr;
    void* chunkProbeContext_ = nullptr;
    // After a job that did not complete (docs/MULTICORE.md §4): its tasks may read the segment table
    // and the history and write the voices, the batches, the mixes and chunkRendered_ until the set
    // is no longer busy.
    bool lateJob_ = false;
    bool holding_ = false;   ///< this block is held: silent, its ticks recorded into holdRow_
    bool blockHeld_ = false; ///< a block was held since the job was given up: every voice missed frames
    /// A reset() came meanwhile: the voices and the history reset when the job lets go.
    bool resetPending_ = false;
    /// A held block's ticks, recorded for the levels they report to the pool and read by nothing.
    VoiceTick holdRow_[kVoices] = {};
    Stats stats_{};
    const params::Pipeline* pipeline_ = nullptr; ///< the block's pipeline, for control values at ticks
    // Envelope times in force (set from the parameters at ticks).
    float appliedAttack_ = -1.0f;
    float appliedDecay_ = -1.0f;
    float appliedSustain_ = -1.0f;
    float appliedRelease_ = -1.0f;
    std::uint32_t waveformIndex_ = 0;
    std::uint32_t cutoffIndex_ = 0;
    /// The cutoff's Spec, taken at configure: the voices read it at every tick on the worker threads,
    /// and reaching table(), a function-local static, there took MSVC's thread-safe-statics lock the
    /// first time each thread got there (found by the guard's lock interposition, 2026-09-30).
    const params::Spec* cutoffSpec_ = nullptr;
    std::uint32_t resonanceIndex_ = 0;
    std::uint32_t attackIndex_ = 0;
    std::uint32_t decayIndex_ = 0;
    std::uint32_t sustainIndex_ = 0;
    std::uint32_t releaseIndex_ = 0;
    std::uint32_t filterEnvIndex_ = 0;
    std::uint32_t unisonIndex_ = 0;
    std::uint32_t detuneIndex_ = 0;
    std::uint32_t spreadIndex_ = 0;
    std::uint32_t gainIndex_ = 0;
};

static_assert(processor::Model<PolySynth>);
static_assert(processor::ModulatingModel<PolySynth>);
static_assert(processor::BlockPreparingModel<PolySynth>);

/// Registers "keel.PolySynth" with the render registry so keel-render can render it.
void registerPolySynth();

} // namespace keel::examples
