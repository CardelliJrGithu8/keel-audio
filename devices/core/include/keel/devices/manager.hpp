#pragma once

#include <keel/devices/device.hpp>
#include <keel/devices/midi.hpp>

#include <memory>
#include <span>
#include <string_view>
#include <vector>

// The device manager (docs/DEVICES.md): owns the platform's audio and MIDI backends, lists every
// device across them, routes an open request to the backend named by the device id, and reports
// device changes for the owner to poll. Threads: Control.

namespace keel::devices {

class DeviceManager {
public:
    /// Registers the platform's backends (WASAPI and WinMM on Windows) and the null backend.
    [[nodiscard]] static std::unique_ptr<DeviceManager> create(const base::NonRealtime& nrt);
    /// An empty manager for tests that add their own backends.
    DeviceManager() = default;

    void addAudioBackend(std::unique_ptr<AudioBackend> backend);
    void addMidiBackend(std::unique_ptr<MidiBackend> backend);
    [[nodiscard]] std::span<const std::unique_ptr<AudioBackend>> audioBackends() const noexcept { return audio_; }
    [[nodiscard]] std::span<const std::unique_ptr<MidiBackend>> midiBackends() const noexcept { return midi_; }
    [[nodiscard]] AudioBackend* audioBackend(std::string_view name) const noexcept;
    [[nodiscard]] MidiBackend* midiBackend(std::string_view name) const noexcept;

    /// Every device of every backend, in backend order.
    [[nodiscard]] base::Result<std::vector<DeviceInfo>> audioDevices(const base::NonRealtime& nrt, Direction direction);
    [[nodiscard]] base::Result<std::vector<MidiDeviceInfo>> midiDevices(const base::NonRealtime& nrt, Direction direction);
    /// Resolves a user's choice: an exact id, or a case-insensitive substring of a device name
    /// (the first match in listing order). Null when nothing matches.
    [[nodiscard]] const DeviceInfo* findAudio(std::span<const DeviceInfo> devices, std::string_view idOrName) const noexcept;
    [[nodiscard]] const MidiDeviceInfo* findMidi(std::span<const MidiDeviceInfo> devices, std::string_view idOrName) const noexcept;

    /// Opens a stream on the backend of the output device id (the first audio backend when the
    /// id is empty or unqualified).
    [[nodiscard]] base::Result<std::unique_ptr<AudioStream>> open(const base::NonRealtime& nrt, const StreamConfig& config,
                                                                  StreamClient& client);
    [[nodiscard]] base::Result<std::unique_ptr<MidiInput>> openMidiInput(const base::NonRealtime& nrt, std::string_view id,
                                                                         MidiInputClient& client);
    [[nodiscard]] base::Result<std::unique_ptr<MidiOutput>> openMidiOutput(const base::NonRealtime& nrt, std::string_view id);

    /// True once since any backend saw a device change.
    [[nodiscard]] bool takeDevicesChanged() noexcept;

private:
    std::vector<std::unique_ptr<AudioBackend>> audio_;
    std::vector<std::unique_ptr<MidiBackend>> midi_;
};

} // namespace keel::devices
