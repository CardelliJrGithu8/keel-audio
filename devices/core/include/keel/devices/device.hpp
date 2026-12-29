#pragma once

#include <keel/audio/view.hpp>
#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/base/types.hpp>
#include <keel/rt/realtime.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// Audio devices (docs/DEVICES.md, docs/ARCHITECTURE.md §12, R-DEV-01..03). A backend enumerates
// devices and opens streams; a stream owns the realtime thread, converts the device's native
// format to planar float at the edge and calls its client once per period with a realtime token.
// Backends: WASAPI (Windows), the null backend everywhere (tests, headless runs without hardware);
// CoreAudio arrives with M11. Threads: enumeration and open/start/stop are Control; `render`
// runs on the stream's realtime thread.

namespace keel::devices {

enum class Direction : std::uint8_t { Input, Output };
enum class ShareMode : std::uint8_t {
    Shared,    ///< the system mixer: any rate (converted), other applications keep playing
    Exclusive, ///< the device's native format at its lowest period; other applications are cut off
};

struct DeviceInfo {
    std::string id;      ///< backend-qualified and stable across sessions, e.g. "wasapi:{...}"
    std::string name;    ///< what the user sees
    std::string backend; ///< "wasapi", "null"
    Direction direction = Direction::Output;
    std::uint32_t channels = 0;              ///< the device's channel count in shared mode
    double defaultSampleRate = 0.0;          ///< the shared-mode (mix) rate
    base::Frames defaultBufferFrames = 0;    ///< the engine's default period
    base::Frames minimumBufferFrames = 0;    ///< the smallest period the engine offers
    bool isDefault = false;
    bool supportsExclusive = false;
};

struct StreamConfig {
    std::string outputDevice;        ///< device id; empty: the backend's default output
    std::string inputDevice;         ///< device id; empty: no input
    double sampleRate = 0.0;         ///< 0: the output device's default
    base::Frames bufferFrames = 0;   ///< requested period; 0: the device's default
    std::uint32_t outputChannels = 0; ///< 0: every channel the device has (at most 64)
    std::uint32_t inputChannels = 0;
    ShareMode mode = ShareMode::Shared;
};

/// What a stream actually got.
struct StreamInfo {
    double sampleRate = 0.0;
    base::Frames bufferFrames = 0;     ///< the most frames one callback delivers
    std::uint32_t inputChannels = 0;
    std::uint32_t outputChannels = 0;
    ShareMode mode = ShareMode::Shared;
    base::Frames outputLatency = 0;    ///< device-reported, frames
    base::Frames inputLatency = 0;
    std::string outputDevice;          ///< names
    std::string inputDevice;
    std::string backend;
};

struct StreamStats {
    std::uint64_t callbacks = 0;
    std::uint64_t framesProcessed = 0;
    /// render() calls whose execution time exceeded their own block's length (frames / rate). Not a
    /// dropout count: a late start, a device glitch or starvation is not counted here (docs/DEVICES.md §2).
    std::uint64_t overruns = 0;
    std::uint64_t inputDrops = 0; ///< input frames dropped or padded to follow the output clock
    std::uint64_t worstNanos = 0;
    std::uint64_t lastNanos = 0;
    bool realtimePriority = false; ///< the callback thread runs with realtime scheduling
    /// The longest interval between the starts of two consecutive callbacks since the stream was
    /// first started (a restart does not count the time stopped). It is a raw maximum of scheduling
    /// delay plus the previous callback and the device I/O around it - not a glitch, xrun or missed-
    /// deadline count, and not comparable with StreamBlock::budgetNanos: in WASAPI shared mode one
    /// wake can run several callbacks back to back, so gaps are about 0 inside a wake and about the
    /// engine's period between wakes. Kept by Keel's own device streams; nothing measures it for a
    /// plug-in inside a host.
    std::uint64_t worstStartGapNanos = 0;
    /// Capture packets the engine flagged as discontinuous, excluding the first after start; one
    /// overrun can flag more than one packet, so this counts flagged packets, not glitches or lost
    /// frames. WASAPI capture only; always 0 without an input and on the null backend.
    std::uint64_t inputDiscontinuities = 0;
};

/// One realtime callback's worth of audio.
struct StreamBlock {
    audio::View<const float> input;    ///< empty without an input device
    audio::View<float> output;         ///< zeroed before the call; write every frame
    base::Frames frames = 0;
    base::SamplePosition position = 0; ///< frames since the stream started
    std::uint64_t budgetNanos = 0;     ///< the period, for deadline accounting
    rt::Realtime* rt = nullptr;
};

class StreamClient {
public:
    virtual ~StreamClient() = default;
    /// Realtime thread: produce `block.frames` frames of output from the input, inside the
    /// stream's realtime scope (`block.rt` is the token; the RT guard is active).
    virtual void render(StreamBlock& block) noexcept = 0;
    /// Control thread, from start(), after the stream is configured and before its first callback.
    virtual void streamStarted(const StreamInfo& info) { static_cast<void>(info); }
    /// Control thread, from stop(), after the last callback.
    virtual void streamStopped() {}
};

class AudioStream {
public:
    virtual ~AudioStream() = default;
    [[nodiscard]] virtual base::Status start(const base::NonRealtime& nrt) = 0;
    virtual void stop(const base::NonRealtime& nrt) = 0;
    [[nodiscard]] virtual bool running() const noexcept = 0;
    /// The device went away or the stream broke; callbacks have ceased. The owner stops and
    /// reopens (polled from the Control thread).
    [[nodiscard]] virtual bool failed() const noexcept = 0;
    [[nodiscard]] virtual const StreamInfo& info() const noexcept = 0;
    [[nodiscard]] virtual StreamStats stats() const noexcept = 0;
};

class AudioBackend {
public:
    virtual ~AudioBackend() = default;
    [[nodiscard]] virtual const char* name() const noexcept = 0;
    [[nodiscard]] virtual base::Result<std::vector<DeviceInfo>> enumerate(const base::NonRealtime& nrt, Direction direction) = 0;
    /// Opens (but does not start) a stream. The client outlives the stream.
    [[nodiscard]] virtual base::Result<std::unique_ptr<AudioStream>> open(const base::NonRealtime& nrt, const StreamConfig& config,
                                                                          StreamClient& client) = 0;
    /// True once since a device appeared, disappeared or the default changed.
    [[nodiscard]] virtual bool takeDevicesChanged() noexcept = 0;
};

/// The backend part of a device id ("wasapi" for "wasapi:{...}"); empty when unqualified.
[[nodiscard]] std::string_view backendOf(std::string_view deviceId) noexcept;

} // namespace keel::devices
