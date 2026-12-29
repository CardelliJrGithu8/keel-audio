#include <keel/events/mpe.hpp>

#include <keel/events/midi1.hpp>

namespace keel::events::mpe {
namespace {

constexpr std::uint8_t kBrightnessController = 74;

[[nodiscard]] NoteId address(std::uint16_t port, std::uint8_t channel, std::int16_t key) noexcept {
    NoteId note;
    note.port = static_cast<std::int16_t>(port);
    note.channel = static_cast<std::int16_t>(channel);
    note.key = key;
    return note;
}

} // namespace

void Decoder::configure(const Config& config) noexcept {
    config_ = config;
    reset();
}

void Decoder::reset() noexcept {
    for (ChannelState& state : state_) {
        state = ChannelState{};
    }
}

bool Decoder::sounding(std::uint8_t channel, std::uint8_t key) const noexcept {
    const ChannelState& state = state_[channel & 0x0Fu];
    return (state.keys[(key & 0x7Fu) >> 5] & (1u << (key & 0x1Fu))) != 0u;
}

const Zone* Decoder::zoneOf(std::uint8_t channel) const noexcept {
    if (config_.lower.contains(channel)) {
        return &config_.lower;
    }
    if (config_.upper.contains(channel)) {
        return &config_.upper;
    }
    return nullptr;
}

std::uint32_t Decoder::emitToChannel(const Zone& zone, std::uint8_t channel, Frames frame, std::uint16_t port,
                                     ExpressionKind kind, double value, std::span<Event> out,
                                     std::uint32_t written) noexcept {
    static_cast<void>(zone);
    if (state_[channel].soundingCount == 0 || written >= out.size()) {
        return written;
    }
    out[written] = Event::makeExpression(frame, address(port, channel, NoteId::kAny), kind, value);
    return written + 1;
}

std::uint32_t Decoder::decode(const Midi1Message& message, Frames frame, std::span<Event> out) noexcept {
    if (message.size < 2 || message.bytes[0] < 0x80 || message.bytes[0] >= 0xF0) {
        return 0;
    }
    const std::uint8_t channel = message.channel();
    const Zone* zone = zoneOf(channel);
    if (zone == nullptr) {
        return 0;
    }
    const std::uint8_t status = message.status();
    const std::uint8_t data1 = message.bytes[1] & 0x7Fu;
    const std::uint8_t data2 = message.bytes[2] & 0x7Fu;
    const bool master = channel == zone->masterChannel;
    ChannelState& state = state_[channel];

    switch (status) {
    case midi1::kNoteOn:
    case midi1::kNoteOff: {
        if (master || out.empty()) {
            return 0; // notes on the master channel are not MPE notes
        }
        const bool on = status == midi1::kNoteOn && data2 != 0;
        const std::uint32_t bit = 1u << (data1 & 0x1Fu);
        std::uint32_t& word = state.keys[data1 >> 5];
        if (on) {
            if ((word & bit) == 0u) {
                word |= bit;
                ++state.soundingCount;
            }
            out[0] = Event::makeNoteOn(frame, address(message.port, channel, data1), midi1::from7(data2), state.bend);
        } else {
            if ((word & bit) != 0u) {
                word &= ~bit;
                --state.soundingCount;
            }
            const float velocity = status == midi1::kNoteOff ? midi1::from7(data2) : 0.5f;
            out[0] = Event::makeNoteOff(frame, address(message.port, channel, data1), velocity);
        }
        return 1;
    }
    case midi1::kPitchBend: {
        const float range = master ? zone->masterBendRange : zone->memberBendRange;
        const float semitones = midi1::bendToSemitones(midi1::bend14(data1, data2), range);
        state.bend = semitones;
        break;
    }
    case midi1::kChannelPressure:
        state.pressure = midi1::from7(data1);
        break;
    case midi1::kControlChange:
        if (data1 != kBrightnessController) {
            return 0;
        }
        state.brightness = midi1::from7(data2);
        break;
    case midi1::kPolyPressure: {
        if (master || out.empty()) {
            return 0;
        }
        out[0] = Event::makeExpression(frame, address(message.port, channel, data1), ExpressionKind::Pressure,
                                       static_cast<double>(midi1::from7(data2)));
        return 1;
    }
    default:
        return 0;
    }

    // A continuous controller: address the notes sounding on the channel, or on every member
    // channel of the zone when it arrived on the master channel. Master and member contributions
    // add: the value delivered is the sum of the master's and the member's.
    ExpressionKind kind = ExpressionKind::Tuning;
    if (status == midi1::kChannelPressure) {
        kind = ExpressionKind::Pressure;
    } else if (status == midi1::kControlChange) {
        kind = ExpressionKind::Brightness;
    }
    const auto valueOf = [&](std::uint8_t member) noexcept -> double {
        const ChannelState& own = state_[member];
        const ChannelState& top = state_[zone->masterChannel];
        switch (kind) {
        case ExpressionKind::Tuning:
            return static_cast<double>(own.bend) + static_cast<double>(top.bend);
        case ExpressionKind::Pressure: {
            const float sum = own.pressure + top.pressure;
            return sum > 1.0f ? 1.0 : static_cast<double>(sum);
        }
        default: {
            const float sum = own.brightness + top.brightness;
            return sum > 1.0f ? 1.0 : static_cast<double>(sum);
        }
        }
    };

    std::uint32_t written = 0;
    if (master) {
        const std::uint8_t last = static_cast<std::uint8_t>(zone->firstMember + zone->memberCount);
        for (std::uint8_t member = zone->firstMember; member < last && member < 16; ++member) {
            written = emitToChannel(*zone, member, frame, message.port, kind, valueOf(member), out, written);
        }
        return written;
    }
    return emitToChannel(*zone, channel, frame, message.port, kind, valueOf(channel), out, written);
}

} // namespace keel::events::mpe
