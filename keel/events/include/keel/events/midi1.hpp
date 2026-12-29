#pragma once

#include <keel/base/platform.hpp>
#include <keel/events/event.hpp>

#include <cstdint>

// MIDI 1.0 ↔ Event (ADR-0006). The codec translates the channel-voice messages that have an
// event in the union — notes, polyphonic and channel pressure, pitch bend — and leaves everything
// else (controllers, program change, system messages) to be carried as raw Midi1 events, which
// products and the MPE decoder interpret. Values are scaled to the union's float ranges.
//
// Threads: realtime. Allocation: none.

namespace keel::events::midi1 {

inline constexpr std::uint8_t kNoteOff = 0x80;
inline constexpr std::uint8_t kNoteOn = 0x90;
inline constexpr std::uint8_t kPolyPressure = 0xA0;
inline constexpr std::uint8_t kControlChange = 0xB0;
inline constexpr std::uint8_t kProgramChange = 0xC0;
inline constexpr std::uint8_t kChannelPressure = 0xD0;
inline constexpr std::uint8_t kPitchBend = 0xE0;
inline constexpr std::uint8_t kSysexStart = 0xF0;
inline constexpr std::uint8_t kSysexEnd = 0xF7;

/// Channel-mode controllers that end sound (control change numbers).
inline constexpr std::uint8_t kAllSoundOff = 120; ///< stop every voice at once, without its release
inline constexpr std::uint8_t kAllNotesOff = 123; ///< release every held note

/// The pitch-bend range most devices assume without configuration.
inline constexpr float kDefaultBendRange = 2.0f;

struct DecodeOptions {
    float bendRangeSemitones = kDefaultBendRange;
    bool noteOnZeroIsOff = true; ///< a note on with velocity 0 is a note off (MIDI 1.0 convention)
};

/// Number of data bytes that follow a status byte (0 for real-time and undefined statuses).
[[nodiscard]] constexpr std::uint8_t dataLength(std::uint8_t status) noexcept {
    if (status < 0x80) {
        return 0;
    }
    if (status < 0xF0) {
        const std::uint8_t kind = status & 0xF0u;
        return (kind == kProgramChange || kind == kChannelPressure) ? 1 : 2;
    }
    switch (status) {
    case 0xF1: // MTC quarter frame
    case 0xF3: // song select
        return 1;
    case 0xF2: // song position
        return 2;
    default:
        return 0;
    }
}

[[nodiscard]] constexpr float from7(std::uint8_t value) noexcept { return static_cast<float>(value & 0x7Fu) / 127.0f; }

[[nodiscard]] constexpr std::uint8_t to7(float value) noexcept {
    const float clamped = value < 0.0f ? 0.0f : (value > 1.0f ? 1.0f : value);
    return static_cast<std::uint8_t>(clamped * 127.0f + 0.5f);
}

[[nodiscard]] constexpr std::uint16_t bend14(std::uint8_t lsb, std::uint8_t msb) noexcept {
    return static_cast<std::uint16_t>(((static_cast<unsigned>(msb) & 0x7Fu) << 7u) | (static_cast<unsigned>(lsb) & 0x7Fu));
}

/// 14-bit bend (8192 is centre) to semitones for the given range.
[[nodiscard]] constexpr float bendToSemitones(std::uint16_t bend, float rangeSemitones) noexcept {
    return (static_cast<float>(bend) - 8192.0f) / 8192.0f * rangeSemitones;
}

/// Semitones to a 14-bit bend for the given range, clamped.
[[nodiscard]] constexpr std::uint16_t semitonesToBend(float semitones, float rangeSemitones) noexcept {
    if (!(rangeSemitones > 0.0f)) {
        return 8192;
    }
    float value = 8192.0f + semitones / rangeSemitones * 8192.0f;
    value = value < 0.0f ? 0.0f : (value > 16383.0f ? 16383.0f : value);
    return static_cast<std::uint16_t>(value + 0.5f);
}

/// True when losing the message would leave sound held: a note off, a note on at velocity 0 (the
/// MIDI 1.0 convention for a note off), All Sound Off or All Notes Off. Only complete three-byte
/// messages qualify. A full events::Stream admits these ahead of everything else (stream.hpp).
///
/// The sustain pedal is left out on purpose, although lifting it releases notes too: pedals send
/// continuous values, and a class that admitted every value below the half-way point ahead of
/// everything else would let one pedal sweep crowd the note offs out of a full stream.
[[nodiscard]] constexpr bool isRelease(const Midi1Message& message) noexcept {
    if (message.size != 3) {
        return false;
    }
    switch (message.status()) {
    case kNoteOff:
        return true;
    case kNoteOn:
        return (message.bytes[2] & 0x7Fu) == 0;
    case kControlChange: {
        const auto controller = static_cast<std::uint8_t>(message.bytes[1] & 0x7Fu);
        return controller == kAllSoundOff || controller == kAllNotesOff;
    }
    default:
        return false; // includes system messages, whose status() reads 0xF0
    }
}

/// Translates one complete channel-voice message. Returns false for messages the union does not
/// name (carry them as Midi1 events) and for malformed input.
[[nodiscard]] bool decode(const Midi1Message& message, Frames frame, const DecodeOptions& options, Event& out) noexcept;

/// Encodes a note, choke or expression event (pressure, or channel-wide tuning) as a MIDI 1.0
/// message; raw Midi1 events pass through. Returns false when the event has no MIDI 1.0 form,
/// including note events without a channel or key.
[[nodiscard]] bool encode(const Event& event, float bendRangeSemitones, Midi1Message& out) noexcept;

/// Byte-stream assembler with running status. Feed bytes one at a time; a complete message is
/// reported through `out`. System exclusive bytes are skipped (the caller collects them from the
/// device stream when it needs them); real-time bytes (0xF8..0xFF) complete immediately and do
/// not disturb running status.
class Parser {
public:
    void reset() noexcept {
        status_ = 0;
        have_ = 0;
        expected_ = 0;
        inSysex_ = false;
    }

    [[nodiscard]] bool feed(std::uint8_t byte, Midi1Message& out) noexcept;
    [[nodiscard]] bool inSysex() const noexcept { return inSysex_; }

private:
    std::uint8_t status_ = 0;
    std::uint8_t data_[2] = {0, 0};
    std::uint8_t expected_ = 0;
    std::uint8_t have_ = 0;
    bool inSysex_ = false;
};

} // namespace keel::events::midi1
