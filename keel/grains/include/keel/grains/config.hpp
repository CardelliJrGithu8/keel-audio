#pragma once

#include <keel/base/result.hpp>
#include <keel/base/types.hpp>
#include <keel/dsp/window.hpp>

#include <cstdint>

// Capacities and per-tick controls of the grain engine (docs/GRAINS.md §1). The split is
// load-bearing: Config holds capacities fixed at prepare(), so every allocation the audio thread
// will ever touch is sized from them; Controls and StreamControls are plain values in DSP units
// set once per control tick, so the engine knows nothing about parameters and any product can
// drive it. Ported from Substrate's granular module (ADR-0017).

namespace keel::grains {

/// Where a grain reads from.
enum class SourceKind : std::uint8_t {
    Empty = 0,
    Sample,   ///< guarded linear memory (grains::Sample or any owner that pads its channels)
    Ring,     ///< a power-of-two ring written while the engine runs (grains::LiveRing)
};

/// How a stream decides when to spawn grains.
enum class TriggerMode : std::uint8_t {
    Density,  ///< grains per second, a fractional grid with deterministic jitter
    Rate,     ///< strictly periodic, phase kept in absolute frames
    External, ///< only from triggerGrain()
};

/// How a grain's start position in its source is chosen.
enum class PositionMode : std::uint8_t {
    Fixed,          ///< `position`, plus spray
    Scan,           ///< `position` advancing at scanSpeed since the stream was armed, wrapped into the region
    RandomInRegion, ///< uniform over the region
    BehindWriteHead ///< a ring source: `position` seconds behind the write head, plus spray
};

/// What to do when a birth would exceed the active-grain limit. Every policy is deterministic:
/// ties break on the grain's birth sequence number, which is unique.
enum class StealPolicy : std::uint8_t {
    Oldest,    ///< lowest birth sequence
    Quietest,  ///< smallest current window value times amplitude
    Newest,    ///< highest birth sequence
    RefuseNew, ///< drop the birth instead of stealing
};

/// The kernel a grain reads its source through (dsp::interp). It sets how accurately a read
/// between two source frames reconstructs the source (the error tables in keel/dsp/sinc_table.hpp),
/// not whether a pitched-up grain aliases: every policy keeps one kernel built for the source's
/// band whatever the increment, so none band-limits a read faster than 1x, and the more accurate
/// the policy the more of the fold it passes (docs/GRAINS.md §5).
enum class Interpolation : std::uint8_t { Linear, Hermite4, Sinc8, Sinc16 };

/// Capacities. Fixed at prepare(); changing any of them requires a re-prepare.
struct Config {
    std::uint32_t maxGrains = 4096;  ///< pool capacity, the hard ceiling on simultaneous grains
    std::uint32_t maxStreams = 16;   ///< scheduler lanes; a polyphonic product uses one per voice
    std::uint32_t maxSources = 8;    ///< source slots this engine can address
    std::uint32_t outputChannels = 2;
    Interpolation interpolation = Interpolation::Hermite4;
    /// Render grains lane-parallel, eight per batch, through the per-target kernels (every policy
    /// since M29). Off, every grain runs the scalar loop, the reference the batches are tested
    /// against (docs/GRAINS.md §5).
    bool batchGrains = true;
    /// Renderer partition size: one partition is one task when workers are offered. It changes
    /// nothing about the output, only how the work is divided (docs/GRAINS.md §4).
    std::uint32_t grainsPerPartition = 128;
    /// Upper bound on grains one stream may spawn in a single control period, so the per-tick
    /// cost is bounded by a capacity and not by a control value.
    std::uint32_t maxBirthsPerStreamPerTick = 64;

    static constexpr std::uint32_t kMaxGrains = 1u << 20;
    static constexpr std::uint32_t kMaxStreams = 256;
    static constexpr std::uint32_t kMaxSources = 256;

    [[nodiscard]] base::Status validate() const noexcept;
};

/// Global continuous controls, plain units, one set per control tick.
struct Controls {
    float outputGain = 1.0f;
    StealPolicy steal = StealPolicy::Oldest;
    /// User-facing ceiling on simultaneous grains, clamped to Config::maxGrains.
    std::uint32_t maxActiveGrains = 4096;
};

/// Per-stream continuous controls, plain units, one set per stream per control tick. Every
/// field with a `Random` companion is randomised per grain at birth from the derived hash, so
/// two grains born in the same tick differ while the whole engine stays reproducible from the seed.
struct StreamControls {
    bool active = false;      ///< a lane only spawns while this is true and its gate is open
    std::uint32_t source = 0; ///< index into the engine's source views
    // --- when grains are born ---
    TriggerMode trigger = TriggerMode::Density;
    float density = 20.0f;      ///< grains per second (Density)
    float rateHz = 20.0f;       ///< births per second, strictly periodic (Rate)
    float triggerJitter = 0.0f; ///< 0..1 of the interval, randomised per birth
    // --- where they read from ---
    PositionMode positionMode = PositionMode::Fixed;
    double position = 0.0;    ///< seconds into the source (BehindWriteHead: seconds behind the head)
    double scanSpeed = 1.0;   ///< source seconds per second of output (Scan)
    double regionStart = 0.0; ///< seconds; an empty region (start == end) means the whole source
    double regionEnd = 0.0;
    float spray = 0.0f;       ///< seconds of uniform random spread around the position
    // --- what each grain sounds like ---
    float sizeSeconds = 0.08f;
    float sizeRandom = 0.0f; ///< fraction of sizeSeconds
    /// Playback rate: a grain reads 2^(semitones / 12) x sampleRateRatio source frames per output
    /// frame. Above 1 that read is decimation with no lowpass in front, so source content above
    /// sourceRate / (2 x |increment|) folds back under every Interpolation policy; at an integer
    /// increment from a whole-frame start every policy returns the source frames exactly and the
    /// fold is at full level (docs/GRAINS.md §5). The random and glide companions reach it too.
    float pitchSemitones = 0.0f;
    float pitchRandomSemitones = 0.0f;
    float reverseProbability = 0.0f; ///< 0..1
    dsp::WindowType window = dsp::WindowType::Hann;
    float windowShape = 0.5f; ///< 0..1, meaning depends on the type
    float windowShapeRandom = 0.0f;
    float gain = 1.0f;
    float gainRandomDb = 0.0f;
    float pan = 0.0f; ///< -1 left .. +1 right
    float panRandom = 0.0f;
    // --- modulation within one grain's lifetime ---
    float pitchGlideSemitones = 0.0f; ///< added over the grain's life
    float panDrift = 0.0f;            ///< added over the grain's life
};

} // namespace keel::grains
