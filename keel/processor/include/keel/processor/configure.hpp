#pragma once

#include <keel/audio/format.hpp>
#include <keel/audio/layout.hpp>
#include <keel/base/roles.hpp>
#include <keel/base/types.hpp>

#include <cstdint>
#include <span>

// Everything an Instance needs to size its allocations (docs/ARCHITECTURE.md §4 `processor`):
// passed to configure(), which runs on the Control thread with the NonRealtime token and is the
// only place a product allocates for its realtime paths (docs/REALTIME_SAFETY.md RS-3).

namespace keel::processor {

using Frames = base::Frames;

class ModelLink;

enum class RenderMode : std::uint8_t {
    Realtime, ///< deadlines apply; workers may be used
    Offline,  ///< faster than realtime; no deadlines, no worker threads
};

/// The negotiated layout and activation of one bus, in Spec order.
struct BusConfig {
    audio::ChannelLayout layout{};
    bool active = true;
};

struct Configure {
    double sampleRate = 48000.0;
    audio::SampleFormat sampleFormat = audio::SampleFormat::Float32; ///< what the host exchanges; Keel processes float
    Frames minFrames = 1;
    Frames maxFrames = 512;
    std::span<const BusConfig> buses{};
    RenderMode mode = RenderMode::Realtime;
    const base::NonRealtime* nrt = nullptr; ///< the capability token of the configuring thread
    /// Where the model reports what changes after configure (keel/processor/model_link.hpp). The
    /// Instance sets it, whatever the caller passed; null when a model is configured without one.
    ModelLink* link = nullptr;
    /// The engine version to play (Spec::engine, docs/adr/0054-engine-versions.md): the version of
    /// the state the instance holds, or the current one when nothing was loaded. The Instance sets it,
    /// whatever the caller passed. A later load that changes it tells the model with the state it
    /// hands over (EngineVersionedModel), never through another configure.
    std::uint32_t engine = 1;

    [[nodiscard]] constexpr bool isValid() const noexcept {
        return sampleRate > 0.0 && minFrames >= 1 && maxFrames >= minFrames && nrt != nullptr;
    }
};

} // namespace keel::processor
