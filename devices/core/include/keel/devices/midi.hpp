#pragma once

#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/devices/device.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// MIDI devices (docs/DEVICES.md, R-DEV-02). Inputs deliver short messages with arrival times on
// a driver thread; the client hands them to a lock-free queue for the audio thread. Outputs take
// short messages from the Control thread. Backends: WinMM (Windows, MIDI 1.0 bytes); Windows
// MIDI Services and CoreMIDI later. System exclusive is not carried in this version.

namespace keel::devices {

struct MidiDeviceInfo {
    std::string id; ///< backend-qualified, e.g. "winmm:in:2:My Keyboard"
    std::string name;
    std::string backend;
    Direction direction = Direction::Input;
    bool isDefault = false;
};

/// A MIDI 1.0 message of one to three bytes with its arrival time on the monotonic clock.
struct MidiMessage {
    std::uint8_t bytes[3] = {0, 0, 0};
    std::uint8_t size = 0;
    std::uint64_t timestampNanos = 0;
};

class MidiInputClient {
public:
    virtual ~MidiInputClient() = default;
    /// Driver thread: must not block or allocate; push the message to a queue and return.
    virtual void midiReceived(const MidiMessage& message) noexcept = 0;
};

class MidiInput {
public:
    virtual ~MidiInput() = default;
    [[nodiscard]] virtual base::Status start(const base::NonRealtime& nrt) = 0;
    virtual void stop(const base::NonRealtime& nrt) = 0;
    [[nodiscard]] virtual bool running() const noexcept = 0;
    [[nodiscard]] virtual const MidiDeviceInfo& device() const noexcept = 0;
    [[nodiscard]] virtual std::uint64_t messagesReceived() const noexcept = 0;
};

class MidiOutput {
public:
    virtual ~MidiOutput() = default;
    /// Control thread (or any non-realtime thread).
    [[nodiscard]] virtual base::Status send(const MidiMessage& message) noexcept = 0;
    [[nodiscard]] virtual const MidiDeviceInfo& device() const noexcept = 0;
};

class MidiBackend {
public:
    virtual ~MidiBackend() = default;
    [[nodiscard]] virtual const char* name() const noexcept = 0;
    [[nodiscard]] virtual base::Result<std::vector<MidiDeviceInfo>> enumerate(const base::NonRealtime& nrt, Direction direction) = 0;
    [[nodiscard]] virtual base::Result<std::unique_ptr<MidiInput>> openInput(const base::NonRealtime& nrt, std::string_view id,
                                                                            MidiInputClient& client) = 0;
    [[nodiscard]] virtual base::Result<std::unique_ptr<MidiOutput>> openOutput(const base::NonRealtime& nrt, std::string_view id) = 0;
};

/// The byte count of a MIDI 1.0 message from its status byte (0 for system exclusive and
/// data bytes, which are not carried as messages).
[[nodiscard]] constexpr std::uint8_t midiMessageSize(std::uint8_t status) noexcept {
    if (status < 0x80) {
        return 0;
    }
    switch (status & 0xF0) {
    case 0x80:
    case 0x90:
    case 0xA0:
    case 0xB0:
    case 0xE0:
        return 3;
    case 0xC0:
    case 0xD0:
        return 2;
    default:
        break;
    }
    switch (status) {
    case 0xF1:
    case 0xF3:
        return 2;
    case 0xF2:
        return 3;
    case 0xF0:
    case 0xF7:
        return 0;
    default:
        return 1;
    }
}

} // namespace keel::devices
