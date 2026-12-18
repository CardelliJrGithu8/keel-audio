#pragma once

#include <keel/base/platform.hpp>
#include <keel/base/types.hpp>
#include <keel/processor/instance.hpp>
#include <keel/render/audio_file.hpp>
#include <keel/render/block_plan.hpp>
#include <keel/render/timeline.hpp>

#include <cstdint>
#include <optional>
#include <span>
#include <string>

// The offline block loop over a processor::Instance (docs/ARCHITECTURE.md §4 `render`). Ported
// from Substrate's offline host and rebuilt on the Instance contract: per block the renderer maps
// the file buffers to the main buses, delivers the timeline's events and automation, assembles a
// Block inside a realtime scope and calls Instance::process.

namespace keel::render {

// GCC reports the deprecated field below from the struct's own implicit copy, where nobody named it.
// Only that location is quiet: a product that sets the field is still told.
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif
struct RenderOptions {
    bool realtimeCheck = true;               ///< run every process() inside a realtime scope and count guard reports
    bool measure = false;                    ///< time every non-empty block
    Frames zeroLengthEvery = 0;              ///< insert a zero-length call before every Nth non-empty block; 0 = never
    bool inPlace = false;                    ///< alias the main output onto the main input (only with CapabilityInPlace)
    base::SamplePosition startPosition = 0;  ///< position of the first frame; buffer offsets unaffected
    float outputSentinel = 0.0f;             ///< value the output is filled with before the first block
    /// Deprecated since 2026-10-03, goes at 0.2 (docs/SDK.md §5), and ignored: processor::Instance
    /// publishes the parameter snapshot after every block it processes (ADR-0007), so a render
    /// publishes whichever value this holds. True used to add a publication after each block; false
    /// no longer keeps a render from publishing.
    KEEL_DEPRECATED("ignored: processor::Instance publishes the parameter snapshot after every block now")
    bool publishSnapshots = false;
    /// A fixed live clock for this render (processor::Instance::fixLiveClock, docs/adr/0053-live-clock.md):
    /// every block gets this line whatever the render's mode, so a model that plays a live stream can be
    /// rendered under any block plan and compared. The instance's own line is given back at the end.
    /// Unset, the blocks are offline or not by the instance's mode, as always.
    std::optional<processor::LiveClock> liveClock;
};
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

/// The fewest blocks for which the per-block times are 95 % likely to include one above the true
/// 99th percentile, assuming independent blocks: the smallest n with 0.99^n <= 0.05, which is
/// ceil(ln 0.05 / ln 0.99) = 299. keel/bench computes the same number (minSamplesForTail); render
/// does not depend on bench, so the one line is repeated here rather than a module edge added.
/// Below it p99 is underpowered; at or above it p99 is still a point estimate, not a certified one.
inline constexpr std::int64_t kP99TailBlocks = 299;

/// Statistics over the non-empty blocks of one render.
struct BlockStats {
    std::int64_t count = 0;
    Frames smallest = 0;
    Frames largest = 0;
    double meanMicros = 0.0;  ///< measure only (all timing fields)
    double worstMicros = 0.0;
    std::int64_t worstIndex = -1;
    double p50Micros = 0.0;   ///< nearest-rank percentiles of the per-block times
    double p90Micros = 0.0;
    /// Index ceil(0.99 n) - 1 of the sorted times, so for every render of up to 99 blocks it IS the
    /// worst block. A one-second render at 512 frames and 48 kHz has 94.
    double p99Micros = 0.0;

    /// Whether p99 came from fewer than kP99TailBlocks blocks. describe() and `keel profile` mark
    /// the value when it did; the default profile (two seconds at 512 frames, 188 blocks) always is.
    [[nodiscard]] bool p99Underpowered() const noexcept { return count < kP99TailBlocks; }
};

struct RenderStats {
    BlockStats blocks;
    std::uint64_t rtViolations = 0;      ///< guard reports over every process() call
    /// Heap allocations the thread calling process() made inside it (Guarded builds), counted on that thread's own
    /// realtime registration: a worker thread of the model's allocating meanwhile does not count. A thread the
    /// registry has no room for is counted globally instead, which over-reports rather than hides.
    std::uint64_t allocations = 0;
    std::int64_t zeroLengthCalls = 0;
    bool aliased = false;                ///< the main output aliased the main input
    std::uint64_t droppedAutomation = 0; ///< points the inbox could not take
    std::uint64_t droppedEvents = 0;     ///< events the input stream could not take
    std::uint64_t statusCounts[4] = {0, 0, 0, 0}; ///< process() results by ProcessStatus
    float peak = 0.0f;
    double rms = 0.0;
    double dc = 0.0;
    std::int64_t nonFiniteSamples = 0;
    Frames latency = 0;
    Frames tail = 0;
};

/// Renders `input` through an active instance into `output`, which is resized to the main output
/// bus's channel count and the input length (or `frames` when there is no input).
///
/// Preconditions: the instance is active; `input` has 0 channels (silence) or as many as the main
/// input bus; the plan validates against the configured maximum block. Returns false with a
/// message on precondition failures (the instance is not called then).
[[nodiscard]] bool render(processor::Instance& instance, const BlockPlan& plan, const Timeline& timeline,
                          const RenderOptions& options, const AudioFile& input, std::int64_t frames,
                          AudioFile& output, RenderStats& stats, std::string& error);

/// The same render with one file per input bus, in the Spec order of the input buses: `inputs[0]`
/// is the main path (the overload above), `inputs[1]` the next input bus - a sidechain, an aux
/// return - and so on (docs/adr/0049-sidechain-inputs.md rule 5). A null or empty entry, and any
/// bus the span does not reach, is silence at the bus's configured width.
///
/// The render's length is the main path's (or `frames` without one): a shorter file is padded with
/// zeros and a longer one trimmed. A file whose channel count differs from its bus's, or whose
/// sample rate differs from the render's, is refused with a message.
[[nodiscard]] bool render(processor::Instance& instance, const BlockPlan& plan, const Timeline& timeline,
                          const RenderOptions& options, std::span<const AudioFile* const> inputs,
                          std::int64_t frames, AudioFile& output, RenderStats& stats, std::string& error);

/// Peak, RMS, DC and non-finite count of `audio`, added to `stats`.
void accumulateSignalStats(const AudioFile& audio, RenderStats& stats);

[[nodiscard]] std::string describe(const RenderStats& stats);

} // namespace keel::render
