#pragma once

#include <keel/audio/layout.hpp>
#include <keel/audio/view.hpp>
#include <keel/base/types.hpp>
#include <keel/events/stream.hpp>
#include <keel/events/transport.hpp>
#include <keel/params/pipeline.hpp>
#include <keel/processor/live_clock.hpp>
#include <keel/processor/tick_iterator.hpp>
#include <keel/rt/realtime.hpp>

#include <cstdint>
#include <span>

// The per-callback context a product's process() sees, and nothing else (docs/ARCHITECTURE.md §6).
// Assembled by the Instance from what the adapter mapped: active buses with per-channel constant
// masks, event streams in and out, parameter lanes, transport, frame count, absolute position, mode
// flags and the Realtime token.
//
// Threads: realtime. Views and streams are valid for the duration of the call.

namespace keel::rt {
class WorkerSource;
}

namespace keel::processor {

class Feeds;

/// Channels flagged constant carry one value for the whole block (silence, typically); a product
/// may skip them, and must set the output mask for channels it left constant.
using ConstantMask = std::uint64_t;

[[nodiscard]] constexpr bool isConstant(ConstantMask mask, std::uint32_t channel) noexcept {
    return channel < 64 && (mask & (std::uint64_t{1} << channel)) != 0u;
}
[[nodiscard]] constexpr ConstantMask markConstant(ConstantMask mask, std::uint32_t channel) noexcept {
    return channel < 64 ? (mask | (std::uint64_t{1} << channel)) : mask;
}
[[nodiscard]] constexpr ConstantMask allConstant(std::uint32_t channels) noexcept {
    return channels >= 64 ? ~std::uint64_t{0} : ((std::uint64_t{1} << channels) - 1u);
}

/// One input bus as the model sees it, normalised by the Instance (docs/adr/0049-sidechain-inputs.md).
/// `audio` always has the bus's configured channel count and the block's frames; whatever the host
/// left out - an inactive bus, a null channel pointer, fewer channels than the layout - arrives as
/// silence the framework owns, with those channels' constant-mask bits set. A model therefore reads
/// a sidechain without branching on its width. `active` is the bus's activation state from
/// Configure, fixed between activate and deactivate: it says whether the host activated the input,
/// not whether anything is routed to it, and an active bus may carry silence.
struct InputBus {
    audio::View<const float> audio{};
    ConstantMask constantMask = 0;
    audio::ChannelLayout layout{};
    bool active = false;
};

struct OutputBus {
    audio::View<float> audio{};
    ConstantMask constantMask = 0; ///< the product sets bits for channels it left constant
    audio::ChannelLayout layout{};
    bool active = false;
};

/// What process() reports back to the adapter.
enum class ProcessStatus : std::uint8_t {
    Continue, ///< keep calling process; the output is live
    Tail,     ///< the input is silent but a tail is still ringing
    Sleep,    ///< the output is silent and will stay so until something changes
    Error,    ///< the block could not be processed; the output is silence
};

enum BlockFlag : std::uint32_t {
    FlagSteadyTime = 1u << 0,   ///< `position` advances monotonically by `frames` per call
    FlagPrefetch = 1u << 1,     ///< the host renders ahead of the play head
    FlagOffline = 1u << 2,      ///< faster-than-realtime rendering
    FlagHostBypass = 1u << 3,   ///< the host asked for latency-compensated bypass this block
};

/// A piece of a block between two boundaries of interest (control ticks and event frames).
struct Segment {
    Frames start = 0;
    Frames length = 0;
    std::span<const events::Event> events{}; ///< events at the segment's first frame
    [[nodiscard]] constexpr Frames end() const noexcept { return start + length; }
};

struct Block {
    std::span<const InputBus> inputs{};  ///< the Spec's input buses, in Spec order; the Instance normalises them (InputBus)
    std::span<OutputBus> outputs{};      ///< the Spec's output buses, in Spec order
    const events::Stream* eventsIn = nullptr;
    events::Stream* eventsOut = nullptr;
    params::Pipeline* params = nullptr;
    Feeds* feeds = nullptr;                      ///< the instance's feeds: products publish meters, voices, modulation
    const events::Transport* transport = nullptr; ///< null when the host provides none
    Frames frames = 0;
    base::SamplePosition position = 0;           ///< absolute position of frame 0
    std::uint32_t flags = 0;
    rt::Realtime* rt = nullptr;
    rt::WorkerSource* workers = nullptr; ///< workers the adapter offers for this block (docs/MULTICORE.md); null: none
    std::uint64_t budgetNanos = 0;       ///< the block's time budget; the Instance derives it from the frames when 0
    /// How many completed loads (Instance::load, loadStep, loadBytes) the parameter values in this
    /// block's lanes include. It changes in exactly the first block whose values come from a new load,
    /// together with them - never before, never a block late - so a product that treats that block
    /// specially can do it exactly (A Moment In Time's ask, 2026-09-25: its "first tick after a load"
    /// had to be a settle). A refused load does not count. Set before process(); prepareBlock() sees
    /// the previous block's count.
    ///
    /// The count says that a load arrived, not what it carried. That block can carry other news as
    /// well - a host's automation, a press from the editor - so a product that treats it specially
    /// does so only for the loads that carry the value in question: A Moment In Time's first version
    /// took every counted load as given, and a preset load swallowed the RECORD press that arrived
    /// in the same block. Theirs now raises a mark in Model::load for the kinds of load that carry
    /// RECORD (a project, a duplicate) and honours it only in a block whose count changed.
    std::uint32_t loads = 0;
    /// Where this block sits on the machine's monotonic clock, for a model that plays a live external
    /// stream - a camera, a network controller - by the times its samples were captured
    /// (live_clock.hpp, docs/adr/0053-live-clock.md). The Instance sets it. It is null whenever the
    /// block is not processed live - FlagOffline, FlagPrefetch - so an offline render cannot depend on
    /// it. A model never reads a clock itself (RS-2). Last, so that a positional initialiser written
    /// before 2026-10-03 keeps its meaning.
    const LiveClock* live = nullptr;

    [[nodiscard]] constexpr bool has(BlockFlag flag) const noexcept { return (flags & static_cast<std::uint32_t>(flag)) != 0u; }

    /// The parameter's lane for this block. Products cache the index (params::Table::indexOf).
    [[nodiscard]] params::Lane lane(std::uint32_t param) const noexcept {
        return params != nullptr ? params->lane(param) : params::Lane::constant(0.0f, frames);
    }

    /// Splits the block at every control tick and at every frame carrying an input event, and
    /// calls fn(segment) for each piece in order. Within a segment no event arrives after its first
    /// frame, so a product applies `segment.events` and then renders `segment.length` frames with
    /// the lanes' runs. Precondition: params != nullptr (the control interval comes from it).
    template <class Fn>
    void forEachSegment(Fn&& fn) const {
        const Frames interval = params != nullptr ? params->config().controlInterval : Frames{1};
        TickIterator ticks(position, frames, interval);
        TickSegment tick{};
        std::uint32_t next = 0; // index of the next unconsumed event
        while (ticks.next(tick)) {
            Frames cursor = tick.start;
            const Frames stop = tick.end();
            while (cursor < stop) {
                std::span<const events::Event> here{};
                if (eventsIn != nullptr) {
                    const std::uint32_t first = next;
                    while (next < eventsIn->size() && (*eventsIn)[next].frame <= cursor) {
                        ++next;
                    }
                    here = std::span<const events::Event>(eventsIn->begin() + first, next - first);
                }
                Frames end = stop;
                if (eventsIn != nullptr && next < eventsIn->size() && (*eventsIn)[next].frame < stop) {
                    end = (*eventsIn)[next].frame;
                }
                fn(Segment{cursor, end - cursor, here});
                cursor = end;
            }
        }
    }
};

} // namespace keel::processor
