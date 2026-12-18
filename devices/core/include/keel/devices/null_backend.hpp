#pragma once

#include <keel/devices/device.hpp>
#include <keel/devices/midi.hpp>

#include <memory>

// The null backend (docs/DEVICES.md): one silent output and one silent input device that behave
// like real ones. Paced streams run a thread that calls the client once per period on the
// monotonic clock (headless runs, soak tests without hardware); unpaced streams deliver
// callbacks only when pumped from the calling thread (deterministic tests). Threads: Control,
// plus the paced stream's thread.

namespace keel::devices {

struct NullBackendOptions {
    double sampleRate = 48000.0;
    base::Frames bufferFrames = 512;
    std::uint32_t channels = 2;
    bool paced = true; ///< false: callbacks happen in pump() only
};

class NullAudioBackend final : public AudioBackend {
public:
    explicit NullAudioBackend(const NullBackendOptions& options = {}) noexcept : options_(options) {}
    [[nodiscard]] const char* name() const noexcept override { return "null"; }
    [[nodiscard]] base::Result<std::vector<DeviceInfo>> enumerate(const base::NonRealtime& nrt, Direction direction) override;
    [[nodiscard]] base::Result<std::unique_ptr<AudioStream>> open(const base::NonRealtime& nrt, const StreamConfig& config,
                                                                  StreamClient& client) override;
    [[nodiscard]] bool takeDevicesChanged() noexcept override { return false; }

    /// Runs `blocks` callbacks synchronously on every open unpaced stream that is running.
    void pump(const base::NonRealtime& nrt, std::uint32_t blocks);

    static constexpr const char* kOutputId = "null:output";
    static constexpr const char* kInputId = "null:input";

private:
    friend class NullStream;
    NullBackendOptions options_;
    std::vector<class NullStream*> streams_;
};

/// A MIDI backend with no devices, so that code paths expecting one still work.
class NullMidiBackend final : public MidiBackend {
public:
    [[nodiscard]] const char* name() const noexcept override { return "null"; }
    [[nodiscard]] base::Result<std::vector<MidiDeviceInfo>> enumerate(const base::NonRealtime&, Direction) override {
        return std::vector<MidiDeviceInfo>{};
    }
    [[nodiscard]] base::Result<std::unique_ptr<MidiInput>> openInput(const base::NonRealtime&, std::string_view,
                                                                    MidiInputClient&) override {
        return base::baseError(base::BaseError::NotFound, "the null MIDI backend has no devices");
    }
    [[nodiscard]] base::Result<std::unique_ptr<MidiOutput>> openOutput(const base::NonRealtime&, std::string_view) override {
        return base::baseError(base::BaseError::NotFound, "the null MIDI backend has no devices");
    }
};

} // namespace keel::devices
