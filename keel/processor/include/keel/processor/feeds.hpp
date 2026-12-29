#pragma once

#include <keel/base/platform.hpp>
#include <keel/base/types.hpp>
#include <keel/rt/mailbox.hpp>

#include <cstdint>

// Typed lock-free channels from the realtime side to Control (docs/ARCHITECTURE.md §4
// `processor`, "Feeds"): meters, voice counts, modulation values and deadline statistics. Each
// feed is a latest-wins mailbox (rt::Mailbox: triple buffer, one writer, one reader); the audio
// thread publishes from process() through `Block::feeds`, adapters publish deadline statistics
// from their callbacks, and the UI reads on its own thread through `Instance::feeds()`. Values
// are plain aggregates so publishing is a copy. Audio taps for scopes (a ring of recent audio)
// arrive with the editor (M6).

namespace keel::processor {

struct MeterSample {
    static constexpr std::uint32_t kMaxChannels = 16;
    std::uint32_t channels = 0;
    float peak[kMaxChannels]{};
    float rms[kMaxChannels]{};
    base::SamplePosition position = 0; ///< first frame of the block the sample describes
};

struct VoiceInfo {
    std::uint32_t active = 0;
    std::uint32_t capacity = 0;
    std::uint32_t stolen = 0; ///< cumulative
    /// Cumulative: note events a full voices::Pool queue landed before their control tick
    /// (Pool::eventsLandedEarly, RS-13), so an editor can show that the host's blocks brought more than
    /// the queue holds and notes sounded early. 0 for a product whose voices are not a Pool.
    std::uint64_t eventsLandedEarly = 0;
};

struct ModulationSample {
    static constexpr std::uint32_t kMaxValues = 32;
    std::uint32_t count = 0;
    float values[kMaxValues]{};
};

struct DeadlineSample {
    double lastNs = 0.0;
    double meanNs = 0.0;
    double worstNs = 0.0;
    double budgetPercent = 0.0; ///< last block against the block's real-time budget
    std::uint64_t blocks = 0;
    std::uint64_t overruns = 0;
};

/// A product's own state for its editor, where none of the feeds above describes it truthfully: a
/// memory's occupancy, a grain cloud's population, a network's mixing state. The slots carry no
/// names - the product's editor knows what its model published - so the framework needs no schema
/// and a product needs no framework change to add a number. Gauges are instantaneous values,
/// counters monotonic totals (a reader at its own rate differences them), `value` one wide number.
/// Published from process() like the others; latest wins. Asked for by Bad Memory (2026-09-19),
/// whose memory occupancy had been travelling as VoiceInfo, a lie about what the numbers were.
struct ProductSample {
    static constexpr std::uint32_t kGauges = 4;
    static constexpr std::uint32_t kCounters = 3;
    float gauge[kGauges]{};
    std::uint64_t counter[kCounters]{};
    double value = 0.0;
    base::SamplePosition position = 0; ///< first frame of the block the sample describes
};

class Feeds {
public:
    Feeds() noexcept = default;
    Feeds(const Feeds&) = delete;
    Feeds& operator=(const Feeds&) = delete;

    rt::Mailbox<MeterSample> meters;
    rt::Mailbox<VoiceInfo> voices;
    rt::Mailbox<ModulationSample> modulation;
    rt::Mailbox<DeadlineSample> deadlines;
    rt::Mailbox<ProductSample> product;
};

} // namespace keel::processor
