#include <keel/events/midi1.hpp>

namespace keel::events::midi1 {
namespace {

[[nodiscard]] NoteId channelNote(const Midi1Message& message, std::int16_t key) noexcept {
    NoteId note;
    note.port = static_cast<std::int16_t>(message.port);
    note.channel = static_cast<std::int16_t>(message.channel());
    note.key = key;
    return note;
}

} // namespace

bool decode(const Midi1Message& message, Frames frame, const DecodeOptions& options, Event& out) noexcept {
    if (message.size == 0 || message.size > 3 || message.bytes[0] < 0x80 || message.bytes[0] >= 0xF0) {
        return false;
    }
    const std::uint8_t kind = message.status();
    if (message.size != 1u + dataLength(message.bytes[0])) {
        return false;
    }
    const std::uint8_t data1 = message.bytes[1] & 0x7Fu;
    const std::uint8_t data2 = message.bytes[2] & 0x7Fu;
    switch (kind) {
    case kNoteOn:
        if (data2 == 0 && options.noteOnZeroIsOff) {
            out = Event::makeNoteOff(frame, channelNote(message, data1), 0.5f);
        } else {
            out = Event::makeNoteOn(frame, channelNote(message, data1), from7(data2));
        }
        return true;
    case kNoteOff:
        out = Event::makeNoteOff(frame, channelNote(message, data1), from7(data2));
        return true;
    case kPolyPressure:
        out = Event::makeExpression(frame, channelNote(message, data1), ExpressionKind::Pressure, static_cast<double>(from7(data2)));
        return true;
    case kChannelPressure:
        out = Event::makeExpression(frame, channelNote(message, NoteId::kAny), ExpressionKind::Pressure, static_cast<double>(from7(data1)));
        return true;
    case kPitchBend:
        out = Event::makeExpression(frame, channelNote(message, NoteId::kAny), ExpressionKind::Tuning,
                                    static_cast<double>(bendToSemitones(bend14(data1, data2), options.bendRangeSemitones)));
        return true;
    default:
        return false; // controllers, program change: raw pass-through
    }
}

bool encode(const Event& event, float bendRangeSemitones, Midi1Message& out) noexcept {
    if (event.kind == EventKind::Midi1) {
        out = event.midi1;
        return out.size >= 1 && out.size <= 3;
    }
    const NoteId* note = event.noteId();
    if (note == nullptr || note->channel < 0 || note->channel > 15) {
        return false;
    }
    const auto channel = static_cast<std::uint8_t>(note->channel);
    const bool hasKey = note->key >= 0 && note->key <= 127;
    const auto key = static_cast<std::uint8_t>(hasKey ? note->key : 0);
    out = Midi1Message{};
    out.port = note->port >= 0 ? static_cast<std::uint16_t>(note->port) : std::uint16_t{0};

    switch (event.kind) {
    case EventKind::NoteOn: {
        if (!hasKey) {
            return false;
        }
        std::uint8_t velocity = to7(event.noteOn.velocity);
        if (velocity == 0) {
            velocity = 1; // velocity 0 would read as a note off
        }
        out.bytes[0] = static_cast<std::uint8_t>(kNoteOn | channel);
        out.bytes[1] = key;
        out.bytes[2] = velocity;
        out.size = 3;
        return true;
    }
    case EventKind::NoteOff:
    case EventKind::NoteChoke:
        if (!hasKey) {
            return false;
        }
        out.bytes[0] = static_cast<std::uint8_t>(kNoteOff | channel);
        out.bytes[1] = key;
        out.bytes[2] = event.kind == EventKind::NoteOff ? to7(event.noteOff.velocity) : std::uint8_t{0};
        out.size = 3;
        return true;
    case EventKind::NoteExpression: {
        const NoteExpression& expression = event.expression;
        const auto value = static_cast<float>(expression.value);
        if (expression.kind == ExpressionKind::Pressure) {
            if (hasKey) {
                out.bytes[0] = static_cast<std::uint8_t>(kPolyPressure | channel);
                out.bytes[1] = key;
                out.bytes[2] = to7(value);
                out.size = 3;
            } else {
                out.bytes[0] = static_cast<std::uint8_t>(kChannelPressure | channel);
                out.bytes[1] = to7(value);
                out.size = 2;
            }
            return true;
        }
        if (expression.kind == ExpressionKind::Tuning && !hasKey) {
            const std::uint16_t bend = semitonesToBend(value, bendRangeSemitones);
            out.bytes[0] = static_cast<std::uint8_t>(kPitchBend | channel);
            out.bytes[1] = static_cast<std::uint8_t>(bend & 0x7Fu);
            out.bytes[2] = static_cast<std::uint8_t>((bend >> 7) & 0x7Fu);
            out.size = 3;
            return true;
        }
        return false;
    }
    default:
        return false;
    }
}

bool Parser::feed(std::uint8_t byte, Midi1Message& out) noexcept {
    if (byte >= 0xF8) { // real-time: one byte, never disturbs running status or sysex
        out = Midi1Message{{byte, 0, 0}, 1, 0};
        return true;
    }
    if (byte == kSysexStart) {
        inSysex_ = true;
        status_ = 0;
        have_ = 0;
        return false;
    }
    if (byte == kSysexEnd) {
        inSysex_ = false;
        return false;
    }
    if (inSysex_) {
        if (byte < 0x80) {
            return false; // a byte of the message
        }
        // Any status byte but a real-time one ends a system-exclusive message that never sent its
        // 0xF7 (MIDI 1.0), and then counts as itself. Until 2026-11-11 the parser stayed in the
        // message, and a cable pulled mid-dump silenced every note until an 0xF7 happened by.
        inSysex_ = false;
    }
    if (byte >= 0x80) { // a new status
        status_ = byte;
        expected_ = dataLength(byte);
        have_ = 0;
        if (expected_ == 0) {
            out = Midi1Message{{byte, 0, 0}, 1, 0};
            status_ = byte < 0xF0 ? byte : std::uint8_t{0}; // system common cancels running status
            return true;
        }
        return false;
    }
    if (status_ == 0) {
        return false; // a data byte without a status: discarded
    }
    data_[have_++] = byte;
    if (have_ < expected_) {
        return false;
    }
    out = Midi1Message{{status_, data_[0], expected_ == 2 ? data_[1] : std::uint8_t{0}},
                       static_cast<std::uint8_t>(1 + expected_), 0};
    have_ = 0; // running status: the next data bytes reuse status_
    if (status_ >= 0xF0) {
        status_ = 0;
    }
    return true;
}

} // namespace keel::events::midi1
