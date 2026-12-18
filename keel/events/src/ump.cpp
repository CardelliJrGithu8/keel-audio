#include <keel/events/ump.hpp>

#include <keel/events/midi1.hpp>

namespace keel::events::ump {
namespace {

[[nodiscard]] NoteId packetNote(const UmpMessage& packet, std::int16_t key) noexcept {
    NoteId note;
    note.port = static_cast<std::int16_t>(packet.port);
    note.channel = static_cast<std::int16_t>(packet.words[0] >> 16 & 0x0Fu);
    note.key = key;
    return note;
}

[[nodiscard]] constexpr std::uint8_t statusNibble(std::uint32_t word0) noexcept {
    return static_cast<std::uint8_t>((word0 >> 20) & 0x0Fu);
}
[[nodiscard]] constexpr std::uint8_t byte2(std::uint32_t word0) noexcept { return static_cast<std::uint8_t>((word0 >> 8) & 0xFFu); }
[[nodiscard]] constexpr std::uint8_t byte3(std::uint32_t word0) noexcept { return static_cast<std::uint8_t>(word0 & 0xFFu); }

[[nodiscard]] constexpr std::uint32_t word0(std::uint8_t group, Midi2Status status, std::uint8_t channel, std::uint8_t b2,
                                            std::uint8_t b3) noexcept {
    return (static_cast<std::uint32_t>(MessageType::Midi2ChannelVoice) << 28) |
           (static_cast<std::uint32_t>(group & 0x0Fu) << 24) | (static_cast<std::uint32_t>(status) << 20) |
           (static_cast<std::uint32_t>(channel & 0x0Fu) << 16) | (static_cast<std::uint32_t>(b2) << 8) |
           static_cast<std::uint32_t>(b3);
}

/// Pitch 7.9 fixed point (semitones) from a note attribute.
[[nodiscard]] constexpr float pitch79(std::uint16_t attribute) noexcept { return static_cast<float>(attribute) / 512.0f; }
[[nodiscard]] constexpr std::uint16_t toPitch79(float semitones) noexcept {
    const float clamped = semitones < 0.0f ? 0.0f : (semitones > 127.998f ? 127.998f : semitones);
    return static_cast<std::uint16_t>(clamped * 512.0f + 0.5f);
}
/// Pitch 7.25 fixed point (semitones) from a registered per-note controller value.
[[nodiscard]] constexpr float pitch725(std::uint32_t value) noexcept { return static_cast<float>(static_cast<double>(value) / 33554432.0); }

[[nodiscard]] bool decodeMidi2(const UmpMessage& packet, Frames frame, const DecodeOptions& options, Event& out) noexcept {
    const std::uint32_t w0 = packet.words[0];
    const std::uint32_t w1 = packet.words[1];
    const auto status = static_cast<Midi2Status>(statusNibble(w0));
    const std::uint8_t index = byte2(w0);
    switch (status) {
    case Midi2Status::NoteOn:
    case Midi2Status::NoteOff: {
        const NoteId note = packetNote(packet, static_cast<std::int16_t>(index & 0x7Fu));
        const auto velocity = static_cast<std::uint16_t>(w1 >> 16);
        float tuning = 0.0f;
        if (byte3(w0) == kAttributePitch79) {
            tuning = pitch79(static_cast<std::uint16_t>(w1 & 0xFFFFu)) - static_cast<float>(note.key);
        }
        if (status == Midi2Status::NoteOn) {
            out = Event::makeNoteOn(frame, note, from16(velocity), tuning);
        } else {
            out = Event::makeNoteOff(frame, note, from16(velocity));
        }
        return true;
    }
    case Midi2Status::PolyPressure:
        out = Event::makeExpression(frame, packetNote(packet, static_cast<std::int16_t>(index & 0x7Fu)),
                                    ExpressionKind::Pressure, from32(w1));
        return true;
    case Midi2Status::ChannelPressure:
        out = Event::makeExpression(frame, packetNote(packet, NoteId::kAny), ExpressionKind::Pressure, from32(w1));
        return true;
    case Midi2Status::PitchBend:
        out = Event::makeExpression(frame, packetNote(packet, NoteId::kAny), ExpressionKind::Tuning,
                                    static_cast<double>(bendToSemitones(w1, options.bendRangeSemitones)));
        return true;
    case Midi2Status::PerNotePitchBend:
        out = Event::makeExpression(frame, packetNote(packet, static_cast<std::int16_t>(index & 0x7Fu)),
                                    ExpressionKind::Tuning, static_cast<double>(bendToSemitones(w1, options.perNoteBendRangeSemitones)));
        return true;
    case Midi2Status::RegisteredPerNoteController: {
        const NoteId note = packetNote(packet, static_cast<std::int16_t>(index & 0x7Fu));
        switch (byte3(w0)) {
        case kPerNotePitch:
            out = Event::makeExpression(frame, note, ExpressionKind::Tuning, static_cast<double>(pitch725(w1) - static_cast<float>(note.key)));
            return true;
        case kPerNoteVolume:
            out = Event::makeExpression(frame, note, ExpressionKind::Volume, from32(w1));
            return true;
        case kPerNotePan:
            out = Event::makeExpression(frame, note, ExpressionKind::Pan, from32(w1));
            return true;
        case kPerNoteExpression:
            out = Event::makeExpression(frame, note, ExpressionKind::Expression, from32(w1));
            return true;
        case kPerNoteBrightness:
            out = Event::makeExpression(frame, note, ExpressionKind::Brightness, from32(w1));
            return true;
        case kPerNoteVibratoDepth:
            out = Event::makeExpression(frame, note, ExpressionKind::Vibrato, from32(w1));
            return true;
        default:
            return false;
        }
    }
    default:
        return false; // controllers, program change, management: raw pass-through
    }
}

} // namespace

bool decode(const UmpMessage& packet, Frames frame, const DecodeOptions& options, Event& out) noexcept {
    const std::uint8_t type = packet.messageType();
    if (packet.wordCount == 0 || packet.wordCount != wordCount(type)) {
        return false;
    }
    if (type == static_cast<std::uint8_t>(MessageType::Midi2ChannelVoice)) {
        return decodeMidi2(packet, frame, options, out);
    }
    if (type == static_cast<std::uint8_t>(MessageType::Midi1ChannelVoice)) {
        const std::uint32_t w0 = packet.words[0];
        Midi1Message message;
        message.bytes[0] = static_cast<std::uint8_t>((w0 >> 16) & 0xFFu);
        message.bytes[1] = byte2(w0);
        message.bytes[2] = byte3(w0);
        message.size = static_cast<std::uint8_t>(1 + midi1::dataLength(message.bytes[0]));
        message.port = packet.port;
        midi1::DecodeOptions midiOptions;
        midiOptions.bendRangeSemitones = options.bendRangeSemitones;
        return midi1::decode(message, frame, midiOptions, out);
    }
    return false;
}

bool encode(const Event& event, std::uint8_t group, const DecodeOptions& options, UmpMessage& out) noexcept {
    if (event.kind == EventKind::Ump) {
        out = event.ump;
        return out.wordCount >= 1 && out.wordCount <= 4;
    }
    const NoteId* note = event.noteId();
    if (note == nullptr || note->channel < 0 || note->channel > 15) {
        return false;
    }
    const auto channel = static_cast<std::uint8_t>(note->channel);
    const bool hasKey = note->key >= 0 && note->key <= 127;
    const auto key = static_cast<std::uint8_t>(hasKey ? note->key : 0);
    out = UmpMessage{};
    out.wordCount = 2;
    out.port = note->port >= 0 ? static_cast<std::uint16_t>(note->port) : std::uint16_t{0};

    switch (event.kind) {
    case EventKind::NoteOn: {
        if (!hasKey) {
            return false;
        }
        const bool tuned = event.noteOn.tuning != 0.0f;
        out.words[0] = word0(group, Midi2Status::NoteOn, channel, key, tuned ? kAttributePitch79 : std::uint8_t{0});
        const std::uint16_t attribute = tuned ? toPitch79(static_cast<float>(key) + event.noteOn.tuning) : std::uint16_t{0};
        out.words[1] = (static_cast<std::uint32_t>(to16(event.noteOn.velocity)) << 16) | attribute;
        return true;
    }
    case EventKind::NoteOff:
    case EventKind::NoteChoke: {
        if (!hasKey) {
            return false;
        }
        out.words[0] = word0(group, Midi2Status::NoteOff, channel, key, 0);
        const std::uint16_t velocity = event.kind == EventKind::NoteOff ? to16(event.noteOff.velocity) : std::uint16_t{0};
        out.words[1] = static_cast<std::uint32_t>(velocity) << 16;
        return true;
    }
    case EventKind::NoteExpression: {
        const NoteExpression& expression = event.expression;
        switch (expression.kind) {
        case ExpressionKind::Pressure:
            if (hasKey) {
                out.words[0] = word0(group, Midi2Status::PolyPressure, channel, key, 0);
            } else {
                out.words[0] = word0(group, Midi2Status::ChannelPressure, channel, 0, 0);
            }
            out.words[1] = to32(expression.value);
            return true;
        case ExpressionKind::Tuning:
            if (hasKey) {
                out.words[0] = word0(group, Midi2Status::PerNotePitchBend, channel, key, 0);
                out.words[1] = semitonesToBend(static_cast<float>(expression.value), options.perNoteBendRangeSemitones);
            } else {
                out.words[0] = word0(group, Midi2Status::PitchBend, channel, 0, 0);
                out.words[1] = semitonesToBend(static_cast<float>(expression.value), options.bendRangeSemitones);
            }
            return true;
        case ExpressionKind::Volume:
        case ExpressionKind::Pan:
        case ExpressionKind::Expression:
        case ExpressionKind::Brightness:
        case ExpressionKind::Vibrato: {
            if (!hasKey) {
                return false;
            }
            std::uint8_t index = kPerNoteVolume;
            switch (expression.kind) {
            case ExpressionKind::Pan:
                index = kPerNotePan;
                break;
            case ExpressionKind::Expression:
                index = kPerNoteExpression;
                break;
            case ExpressionKind::Brightness:
                index = kPerNoteBrightness;
                break;
            case ExpressionKind::Vibrato:
                index = kPerNoteVibratoDepth;
                break;
            default:
                break;
            }
            out.words[0] = word0(group, Midi2Status::RegisteredPerNoteController, channel, key, index);
            out.words[1] = to32(expression.value);
            return true;
        }
        }
        return false;
    }
    default:
        return false;
    }
}

} // namespace keel::events::ump
