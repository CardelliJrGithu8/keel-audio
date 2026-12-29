// Fuzz target: MIDI 1.0, MPE and UMP decoding of arbitrary bytes into events, and the UMP
// encoder on the events that came out.
#include <keel/events/midi1.hpp>
#include <keel/events/mpe.hpp>
#include <keel/events/ump.hpp>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    using namespace keel;
    events::midi1::DecodeOptions midiOptions;
    events::ump::DecodeOptions umpOptions;
    events::mpe::Decoder mpe;
    mpe.configure(events::mpe::Config::lowerZone(15));
    events::Event fan[events::mpe::Decoder::kMaxFanOut];
    base::Frames frame = 0;
    for (std::size_t at = 0; at + 4 <= size; at += 4) {
        events::Midi1Message message;
        message.bytes[0] = data[at];
        message.bytes[1] = data[at + 1];
        message.bytes[2] = data[at + 2];
        message.size = static_cast<std::uint8_t>(1 + data[at + 3] % 3);
        message.port = static_cast<std::uint16_t>(data[at + 3] >> 6);
        events::Event out;
        static_cast<void>(events::midi1::decode(message, frame, midiOptions, out));
        static_cast<void>(mpe.decode(message, frame, std::span<events::Event>(fan)));
        ++frame;
    }
    for (std::size_t at = 0; at + 17 <= size; at += 17) {
        events::UmpMessage packet;
        std::memcpy(packet.words, data + at, 16);
        packet.wordCount = static_cast<std::uint8_t>(1 + data[at + 16] % 4);
        events::Event out;
        if (events::ump::decode(packet, frame, umpOptions, out)) {
            events::UmpMessage back;
            static_cast<void>(events::ump::encode(out, packet.group(), umpOptions, back));
        }
        ++frame;
    }
    return 0;
}
