#pragma once

#include <keel/base/platform.hpp>
#include <keel/events/event.hpp>
#include <keel/events/midi1.hpp>

#include <cstdint>

// Universal MIDI Packet (MIDI 2.0) ↔ Event (ADR-0006). MIDI 2.0 channel-voice packets carry
// 16-bit velocities, 32-bit pressures, controllers and bends, per-note pitch bend and registered
// per-note controllers; the codec maps the ones the union names and passes the rest through as
// raw Ump events. MIDI 1.0 channel-voice packets (message type 2) decode through the MIDI 1.0
// rules with 7-bit values.
//
// Threads: realtime. Allocation: none.

namespace keel::events::ump {

enum class MessageType : std::uint8_t {
    Utility = 0x0,
    System = 0x1,
    Midi1ChannelVoice = 0x2,
    SysEx7 = 0x3,
    Midi2ChannelVoice = 0x4,
    Data128 = 0x5,
};

/// MIDI 2.0 channel-voice status nibbles.
enum class Midi2Status : std::uint8_t {
    RegisteredPerNoteController = 0x0,
    AssignablePerNoteController = 0x1,
    RegisteredController = 0x2,
    AssignableController = 0x3,
    RelativeRegisteredController = 0x4,
    RelativeAssignableController = 0x5,
    PerNotePitchBend = 0x6,
    NoteOff = 0x8,
    NoteOn = 0x9,
    PolyPressure = 0xA,
    ControlChange = 0xB,
    ProgramChange = 0xC,
    ChannelPressure = 0xD,
    PitchBend = 0xE,
    PerNoteManagement = 0xF,
};

/// Registered per-note controller indices the codec maps to expression kinds.
inline constexpr std::uint8_t kPerNotePitch = 3;      ///< absolute pitch, 7.25 fixed point
inline constexpr std::uint8_t kPerNoteVolume = 7;
inline constexpr std::uint8_t kPerNotePan = 10;
inline constexpr std::uint8_t kPerNoteExpression = 11;
inline constexpr std::uint8_t kPerNoteBrightness = 74;
inline constexpr std::uint8_t kPerNoteVibratoDepth = 77;

/// Note-on/off attribute type: pitch 7.9 (absolute note pitch in semitones).
inline constexpr std::uint8_t kAttributePitch79 = 3;

/// Words in a packet of the given message type (the type nibble of the first word).
[[nodiscard]] constexpr std::uint8_t wordCount(std::uint8_t messageType) noexcept {
    switch (messageType & 0x0Fu) {
    case 0x0:
    case 0x1:
    case 0x2:
    case 0x6:
    case 0x7:
        return 1;
    case 0x3:
    case 0x4:
    case 0x8:
    case 0x9:
    case 0xA:
        return 2;
    case 0xB:
    case 0xC:
        return 3;
    default:
        return 4;
    }
}

[[nodiscard]] constexpr float from16(std::uint16_t value) noexcept { return static_cast<float>(value) / 65535.0f; }
[[nodiscard]] constexpr double from32(std::uint32_t value) noexcept { return static_cast<double>(value) / 4294967295.0; }

[[nodiscard]] constexpr std::uint16_t to16(float value) noexcept {
    const float clamped = value < 0.0f ? 0.0f : (value > 1.0f ? 1.0f : value);
    return static_cast<std::uint16_t>(clamped * 65535.0f + 0.5f);
}
[[nodiscard]] constexpr std::uint32_t to32(double value) noexcept {
    const double clamped = value < 0.0 ? 0.0 : (value > 1.0 ? 1.0 : value);
    return static_cast<std::uint32_t>(clamped * 4294967295.0 + 0.5);
}

/// 32-bit bend (0x80000000 is centre) to semitones for the given range.
[[nodiscard]] constexpr float bendToSemitones(std::uint32_t bend, float rangeSemitones) noexcept {
    return static_cast<float>((static_cast<double>(bend) - 2147483648.0) / 2147483648.0) * rangeSemitones;
}
[[nodiscard]] constexpr std::uint32_t semitonesToBend(float semitones, float rangeSemitones) noexcept {
    if (!(rangeSemitones > 0.0f)) {
        return 0x80000000u;
    }
    double value = 2147483648.0 + static_cast<double>(semitones) / static_cast<double>(rangeSemitones) * 2147483648.0;
    value = value < 0.0 ? 0.0 : (value > 4294967295.0 ? 4294967295.0 : value);
    return static_cast<std::uint32_t>(value + 0.5);
}

/// True when losing the packet would leave sound held (the UMP side of midi1::isRelease): a MIDI
/// 1.0 channel-voice packet that is a release under the MIDI 1.0 rules, or a MIDI 2.0 note off or
/// control change at index 120 or 123 (All Sound Off, All Notes Off). A MIDI 2.0 note on is a note
/// on at every velocity, 0 included. A packet whose word count does not match its type, which
/// decode() refuses, is not a release either.
[[nodiscard]] constexpr bool isRelease(const UmpMessage& packet) noexcept {
    const std::uint8_t type = packet.messageType();
    if (packet.wordCount != wordCount(type)) {
        return false;
    }
    const std::uint32_t w0 = packet.words[0];
    if (type == static_cast<std::uint8_t>(MessageType::Midi1ChannelVoice)) {
        Midi1Message message;
        message.bytes[0] = static_cast<std::uint8_t>((w0 >> 16) & 0xFFu);
        message.bytes[1] = static_cast<std::uint8_t>((w0 >> 8) & 0xFFu);
        message.bytes[2] = static_cast<std::uint8_t>(w0 & 0xFFu);
        message.size = static_cast<std::uint8_t>(1 + midi1::dataLength(message.bytes[0]));
        return midi1::isRelease(message);
    }
    if (type == static_cast<std::uint8_t>(MessageType::Midi2ChannelVoice)) {
        const auto status = static_cast<std::uint8_t>((w0 >> 20) & 0x0Fu);
        const auto index = static_cast<std::uint8_t>((w0 >> 8) & 0x7Fu);
        return status == static_cast<std::uint8_t>(Midi2Status::NoteOff) ||
               (status == static_cast<std::uint8_t>(Midi2Status::ControlChange) &&
                (index == midi1::kAllSoundOff || index == midi1::kAllNotesOff));
    }
    return false;
}

struct DecodeOptions {
    float bendRangeSemitones = 2.0f;        ///< channel pitch bend
    float perNoteBendRangeSemitones = 2.0f; ///< per-note pitch bend
};

/// Translates one packet. Returns false for packets the union does not name (carry them as Ump
/// events) and for malformed packets.
[[nodiscard]] bool decode(const UmpMessage& packet, Frames frame, const DecodeOptions& options, Event& out) noexcept;

/// Encodes a note, choke or expression event as a MIDI 2.0 channel-voice packet in `group`;
/// raw Ump events pass through. Returns false when the event has no packet form.
[[nodiscard]] bool encode(const Event& event, std::uint8_t group, const DecodeOptions& options, UmpMessage& out) noexcept;

} // namespace keel::events::ump
