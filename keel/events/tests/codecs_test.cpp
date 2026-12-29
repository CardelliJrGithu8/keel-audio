// MIDI 1.0 and UMP codecs and the MPE decoder (ADR-0006).

#include <keel/events/midi1.hpp>
#include <keel/events/mpe.hpp>
#include <keel/events/ump.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <array>
#include <cmath>

using namespace keel;
using namespace keel::events;

namespace {

Midi1Message message(uint8_t status, uint8_t data1, uint8_t data2, uint8_t size = 3, uint16_t port = 0) {
    return Midi1Message{{status, data1, data2}, size, port};
}

UmpMessage packet(uint32_t word0, uint32_t word1) {
    UmpMessage p;
    p.words[0] = word0;
    p.words[1] = word1;
    p.wordCount = 2;
    return p;
}

} // namespace

// ---- MIDI 1.0 ---------------------------------------------------------------------------------------

KEEL_TEST(events_midi1_decodes_channel_voice_messages_into_events) {
    const midi1::DecodeOptions options;
    Event event;

    KEEL_REQUIRE(midi1::decode(message(0x93, 60, 100), 7, options, event));
    KEEL_CHECK(event.kind == EventKind::NoteOn);
    KEEL_CHECK_EQ(event.frame, 7u);
    KEEL_CHECK_EQ(event.noteOn.note.channel, 3);
    KEEL_CHECK_EQ(event.noteOn.note.key, 60);
    KEEL_CHECK_EQ(event.noteOn.note.id, NoteId::kAny);
    KEEL_CHECK_NEAR(event.noteOn.velocity, 100.0f / 127.0f, 1e-6f);

    KEEL_REQUIRE(midi1::decode(message(0x93, 60, 0), 0, options, event)); // velocity 0 is a note off
    KEEL_CHECK(event.kind == EventKind::NoteOff);
    KEEL_CHECK_EQ(event.noteOff.velocity, 0.5f);

    KEEL_REQUIRE(midi1::decode(message(0x83, 60, 64), 0, options, event));
    KEEL_CHECK(event.kind == EventKind::NoteOff);
    KEEL_CHECK_NEAR(event.noteOff.velocity, 64.0f / 127.0f, 1e-6f);

    KEEL_REQUIRE(midi1::decode(message(0xA0, 61, 127), 0, options, event));
    KEEL_CHECK(event.kind == EventKind::NoteExpression);
    KEEL_CHECK(event.expression.kind == ExpressionKind::Pressure);
    KEEL_CHECK_EQ(event.expression.note.key, 61);
    KEEL_CHECK_EQ(event.expression.value, 1.0);

    KEEL_REQUIRE(midi1::decode(message(0xD1, 64, 0, 2), 0, options, event)); // channel pressure: key wildcard
    KEEL_CHECK(event.expression.kind == ExpressionKind::Pressure);
    KEEL_CHECK_EQ(event.expression.note.channel, 1);
    KEEL_CHECK_EQ(event.expression.note.key, NoteId::kAny);

    KEEL_REQUIRE(midi1::decode(message(0xE0, 0x00, 0x60), 0, options, event)); // bend 12288 = +half range
    KEEL_CHECK(event.expression.kind == ExpressionKind::Tuning);
    KEEL_CHECK_NEAR(event.expression.value, 1.0, 1e-6);
    KEEL_REQUIRE(midi1::decode(message(0xE0, 0x00, 0x40), 0, options, event)); // centre
    KEEL_CHECK_EQ(event.expression.value, 0.0);

    KEEL_CHECK_FALSE(midi1::decode(message(0xB0, 74, 100), 0, options, event)); // controllers pass through
    KEEL_CHECK_FALSE(midi1::decode(message(0xC0, 5, 0, 2), 0, options, event));
    KEEL_CHECK_FALSE(midi1::decode(message(0x90, 60, 100, 2), 0, options, event)); // wrong length
    KEEL_CHECK_FALSE(midi1::decode(message(0xF8, 0, 0, 1), 0, options, event));    // system real-time
}

KEEL_TEST(events_midi1_encodes_and_round_trips_notes_and_expression) {
    const midi1::DecodeOptions options;
    Midi1Message out;
    Event back;
    const NoteId note{.port = 1, .channel = 5, .key = 72};

    KEEL_REQUIRE(midi1::encode(Event::makeNoteOn(0, note, 0.0f), 2.0f, out)); // velocity 0 must not read as note off
    KEEL_CHECK_EQ(out.bytes[0], 0x95);
    KEEL_CHECK_EQ(out.bytes[1], 72);
    KEEL_CHECK_EQ(out.bytes[2], 1);
    KEEL_CHECK_EQ(out.port, 1);

    KEEL_REQUIRE(midi1::encode(Event::makeNoteOn(0, note, 1.0f), 2.0f, out));
    KEEL_REQUIRE(midi1::decode(out, 0, options, back));
    KEEL_CHECK(back.kind == EventKind::NoteOn);
    KEEL_CHECK_EQ(back.noteOn.velocity, 1.0f);
    KEEL_CHECK_EQ(back.noteOn.note.channel, 5);

    KEEL_REQUIRE(midi1::encode(Event::makeNoteChoke(0, note), 2.0f, out));
    KEEL_CHECK_EQ(out.bytes[0], 0x85);
    KEEL_CHECK_EQ(out.bytes[2], 0);

    KEEL_REQUIRE(midi1::encode(Event::makeExpression(0, note, ExpressionKind::Pressure, 0.5), 2.0f, out));
    KEEL_CHECK_EQ(out.bytes[0], 0xA5);
    KEEL_CHECK_EQ(out.bytes[2], 64);

    const NoteId channelWide{.channel = 5};
    KEEL_REQUIRE(midi1::encode(Event::makeExpression(0, channelWide, ExpressionKind::Tuning, -1.0), 2.0f, out));
    KEEL_CHECK_EQ(out.bytes[0], 0xE5);
    KEEL_REQUIRE(midi1::decode(out, 0, options, back));
    KEEL_CHECK_NEAR(back.expression.value, -1.0, 1e-3);

    KEEL_CHECK_FALSE(midi1::encode(Event::makeExpression(0, note, ExpressionKind::Pan, 0.5), 2.0f, out));
    KEEL_CHECK_FALSE(midi1::encode(Event::makeNoteOn(0, NoteId{.id = 3}, 1.0f), 2.0f, out)); // no channel/key
    KEEL_REQUIRE(midi1::encode(Event::makeMidi1(0, 0xB0, 1, 2, 3), 2.0f, out));
    KEEL_CHECK_EQ(out.bytes[1], 1);
}

KEEL_TEST(events_midi1_parser_handles_running_status_realtime_and_sysex) {
    midi1::Parser parser;
    Midi1Message out;
    const uint8_t bytes[] = {0x90, 0x3C, 0x40, 0x3E, 0x40, 0xF8, 0x3F, 0x40, 0xF0, 0x7E, 0x01, 0xF7, 0x3C, 0x00,
                             0xF2, 0x10, 0x20, 0x3C, 0x40};
    uint32_t notes = 0;
    uint32_t realtime = 0;
    uint32_t songPositions = 0;
    uint32_t others = 0;
    for (const uint8_t byte : bytes) {
        if (!parser.feed(byte, out)) {
            continue;
        }
        if (out.status() == 0x90) {
            ++notes;
        } else if (out.bytes[0] == 0xF8) {
            ++realtime;
        } else if (out.bytes[0] == 0xF2) {
            ++songPositions;
        } else {
            ++others;
        }
    }
    KEEL_CHECK_EQ(notes, 3u);         // 3C, 3E (running status), 3F after the real-time byte; sysex clears running status
    KEEL_CHECK_EQ(realtime, 1u);
    KEEL_CHECK_EQ(songPositions, 1u);
    KEEL_CHECK_EQ(others, 0u);        // data bytes after sysex and after song position have no running status
    KEEL_CHECK_FALSE(parser.inSysex());
}

KEEL_TEST(events_midi1_parser_ends_an_unfinished_sysex_at_the_next_status) {
    // A system-exclusive message that never sends its 0xF7 - a cable pulled mid-dump, a device that
    // was switched off - ends at the next status byte, which then counts as itself (MIDI 1.0). A
    // real-time byte inside it does not end it.
    midi1::Parser parser;
    Midi1Message out;
    const uint8_t unfinished[] = {0xF0, 0x7E, 0x01, 0xF8, 0x02};
    uint32_t realtime = 0;
    for (const uint8_t byte : unfinished) {
        if (parser.feed(byte, out)) {
            KEEL_CHECK_EQ(out.bytes[0], 0xF8);
            ++realtime;
        }
    }
    KEEL_CHECK_EQ(realtime, 1u);
    KEEL_CHECK(parser.inSysex());
    // A note-on ends it and is heard, and running status holds for the note after it.
    KEEL_CHECK_FALSE(parser.feed(0x90, out));
    KEEL_CHECK_FALSE(parser.inSysex());
    KEEL_CHECK_FALSE(parser.feed(0x3C, out));
    KEEL_REQUIRE(parser.feed(0x64, out));
    KEEL_CHECK_EQ(out.status(), 0x90);
    KEEL_CHECK_EQ(out.bytes[1], 0x3C);
    KEEL_CHECK_EQ(out.bytes[2], 0x64);
    KEEL_CHECK_FALSE(parser.feed(0x3E, out));
    KEEL_REQUIRE(parser.feed(0x40, out));
    KEEL_CHECK_EQ(out.bytes[1], 0x3E);
    // So does a one-byte system message, and a new sysex starts a new message.
    KEEL_CHECK_FALSE(parser.feed(0xF0, out));
    KEEL_CHECK(parser.inSysex());
    KEEL_REQUIRE(parser.feed(0xF6, out)); // tune request
    KEEL_CHECK_EQ(out.bytes[0], 0xF6);
    KEEL_CHECK_FALSE(parser.inSysex());
    KEEL_CHECK_FALSE(parser.feed(0xF0, out));
    KEEL_CHECK_FALSE(parser.feed(0xF0, out)); // a second start: still one message, still open
    KEEL_CHECK(parser.inSysex());
    KEEL_CHECK_FALSE(parser.feed(0xF7, out));
    KEEL_CHECK_FALSE(parser.inSysex());
}

// ---- UMP ----------------------------------------------------------------------------------------------

KEEL_TEST(events_ump_decodes_midi2_channel_voice_packets) {
    const ump::DecodeOptions options;
    Event event;

    // Note on, group 0, channel 2, key 60, attribute type 3 (pitch 7.9), velocity 0x8000, pitch 60.5.
    const uint16_t pitch = static_cast<uint16_t>(60.5f * 512.0f);
    KEEL_REQUIRE(ump::decode(packet(0x40923C03u, (0x8000u << 16) | pitch), 3, options, event));
    KEEL_CHECK(event.kind == EventKind::NoteOn);
    KEEL_CHECK_EQ(event.frame, 3u);
    KEEL_CHECK_EQ(event.noteOn.note.channel, 2);
    KEEL_CHECK_EQ(event.noteOn.note.key, 60);
    KEEL_CHECK_NEAR(event.noteOn.velocity, 0x8000 / 65535.0f, 1e-6f);
    KEEL_CHECK_NEAR(event.noteOn.tuning, 0.5f, 1e-6f);

    KEEL_REQUIRE(ump::decode(packet(0x40823C00u, 0x40000000u), 0, options, event));
    KEEL_CHECK(event.kind == EventKind::NoteOff);
    KEEL_CHECK_NEAR(event.noteOff.velocity, 0x4000 / 65535.0f, 1e-6f);

    KEEL_REQUIRE(ump::decode(packet(0x40A23C00u, 0xFFFFFFFFu), 0, options, event));
    KEEL_CHECK(event.expression.kind == ExpressionKind::Pressure);
    KEEL_CHECK_EQ(event.expression.value, 1.0);
    KEEL_CHECK_EQ(event.expression.note.key, 60);

    KEEL_REQUIRE(ump::decode(packet(0x40E20000u, 0x80000000u), 0, options, event)); // bend centre
    KEEL_CHECK(event.expression.kind == ExpressionKind::Tuning);
    KEEL_CHECK_EQ(event.expression.value, 0.0);
    KEEL_CHECK_EQ(event.expression.note.key, NoteId::kAny);
    KEEL_REQUIRE(ump::decode(packet(0x40E20000u, 0xFFFFFFFFu), 0, options, event)); // full up = +range
    KEEL_CHECK_NEAR(event.expression.value, 2.0, 1e-6);

    KEEL_REQUIRE(ump::decode(packet(0x40623C00u, 0xC0000000u), 0, options, event)); // per-note bend, +half
    KEEL_CHECK(event.expression.kind == ExpressionKind::Tuning);
    KEEL_CHECK_EQ(event.expression.note.key, 60);
    KEEL_CHECK_NEAR(event.expression.value, 1.0, 1e-6);

    KEEL_REQUIRE(ump::decode(packet(0x40023C0Au, 0x80000000u), 0, options, event)); // registered per-note pan
    KEEL_CHECK(event.expression.kind == ExpressionKind::Pan);
    KEEL_CHECK_NEAR(event.expression.value, 0.5, 1e-6);
    KEEL_REQUIRE(ump::decode(packet(0x40023C4Au, 0xFFFFFFFFu), 0, options, event)); // brightness
    KEEL_CHECK(event.expression.kind == ExpressionKind::Brightness);
    KEEL_REQUIRE(ump::decode(packet(0x40023C03u, static_cast<uint32_t>(61.25 * 33554432.0)), 0, options, event));
    KEEL_CHECK(event.expression.kind == ExpressionKind::Tuning); // absolute pitch 61.25 on key 60
    KEEL_CHECK_NEAR(event.expression.value, 1.25, 1e-6);

    // MIDI 1.0 channel voice inside UMP: 7-bit values.
    UmpMessage legacy;
    legacy.words[0] = 0x20913C64u;
    legacy.wordCount = 1;
    KEEL_REQUIRE(ump::decode(legacy, 0, options, event));
    KEEL_CHECK(event.kind == EventKind::NoteOn);
    KEEL_CHECK_EQ(event.noteOn.note.channel, 1);
    KEEL_CHECK_NEAR(event.noteOn.velocity, 100.0f / 127.0f, 1e-6f);

    KEEL_CHECK_FALSE(ump::decode(packet(0x40C20000u, 0), 0, options, event)); // program change passes through
    UmpMessage wrong = packet(0x40923C00u, 0);
    wrong.wordCount = 1;
    KEEL_CHECK_FALSE(ump::decode(wrong, 0, options, event));
}

KEEL_TEST(events_ump_encodes_and_round_trips) {
    const ump::DecodeOptions options;
    UmpMessage out;
    Event back;
    const NoteId note{.port = 0, .channel = 9, .key = 48};

    KEEL_REQUIRE(ump::encode(Event::makeNoteOn(0, note, 0.3f, -0.25f), 1, options, out));
    KEEL_CHECK_EQ(out.messageType(), 4);
    KEEL_CHECK_EQ(out.group(), 1);
    KEEL_CHECK_EQ(out.wordCount, 2);
    KEEL_REQUIRE(ump::decode(out, 5, options, back));
    KEEL_CHECK(back.kind == EventKind::NoteOn);
    KEEL_CHECK_EQ(back.frame, 5u);
    KEEL_CHECK_EQ(back.noteOn.note.channel, 9);
    KEEL_CHECK_EQ(back.noteOn.note.key, 48);
    KEEL_CHECK_NEAR(back.noteOn.velocity, 0.3f, 1.0f / 65535.0f);
    KEEL_CHECK_NEAR(back.noteOn.tuning, -0.25f, 1.0f / 512.0f);

    KEEL_REQUIRE(ump::encode(Event::makeNoteOn(0, note, 1.0f), 0, options, out)); // no tuning: no attribute
    KEEL_CHECK_EQ(out.words[0] & 0xFFu, 0u);
    KEEL_REQUIRE(ump::decode(out, 0, options, back));
    KEEL_CHECK_EQ(back.noteOn.tuning, 0.0f);

    KEEL_REQUIRE(ump::encode(Event::makeNoteChoke(0, note), 0, options, out));
    KEEL_REQUIRE(ump::decode(out, 0, options, back));
    KEEL_CHECK(back.kind == EventKind::NoteOff);
    KEEL_CHECK_EQ(back.noteOff.velocity, 0.0f);

    KEEL_REQUIRE(ump::encode(Event::makeExpression(0, note, ExpressionKind::Pan, 0.25), 0, options, out));
    KEEL_REQUIRE(ump::decode(out, 0, options, back));
    KEEL_CHECK(back.expression.kind == ExpressionKind::Pan);
    KEEL_CHECK_NEAR(back.expression.value, 0.25, 1e-9);

    KEEL_REQUIRE(ump::encode(Event::makeExpression(0, note, ExpressionKind::Tuning, 0.5), 0, options, out));
    KEEL_REQUIRE(ump::decode(out, 0, options, back));
    KEEL_CHECK(back.expression.kind == ExpressionKind::Tuning);
    KEEL_CHECK_EQ(back.expression.note.key, 48);
    KEEL_CHECK_NEAR(back.expression.value, 0.5, 1e-6);

    const NoteId channelWide{.channel = 9};
    KEEL_REQUIRE(ump::encode(Event::makeExpression(0, channelWide, ExpressionKind::Pressure, 0.75), 0, options, out));
    KEEL_REQUIRE(ump::decode(out, 0, options, back));
    KEEL_CHECK(back.expression.kind == ExpressionKind::Pressure);
    KEEL_CHECK_EQ(back.expression.note.key, NoteId::kAny);
    KEEL_CHECK_NEAR(back.expression.value, 0.75, 1e-9);

    KEEL_CHECK_FALSE(ump::encode(Event::makeExpression(0, channelWide, ExpressionKind::Pan, 0.5), 0, options, out));
    KEEL_CHECK_FALSE(ump::encode(Event::makeParamValue(0, 1, 2.0), 0, options, out));
}

// ---- MPE ----------------------------------------------------------------------------------------------

KEEL_TEST(events_mpe_decoder_addresses_per_channel_expression_to_notes) {
    mpe::Decoder decoder;
    decoder.configure(mpe::Config::lowerZone(15));
    std::array<Event, mpe::Decoder::kMaxFanOut> out{};

    // Bend on member channel 1 before any note: state only, nothing sounding.
    KEEL_CHECK_EQ(decoder.decode(message(0xE1, 0x00, 0x50), 0, out), 0u); // +0.25 of 48 = +12 semitones
    KEEL_CHECK_NEAR(decoder.bend(1), 12.0f, 1e-4f);

    // The note starts with the channel's bend as its initial tuning.
    KEEL_REQUIRE_EQ(decoder.decode(message(0x91, 60, 100), 4, out), 1u);
    KEEL_CHECK(out[0].kind == EventKind::NoteOn);
    KEEL_CHECK_EQ(out[0].frame, 4u);
    KEEL_CHECK_EQ(out[0].noteOn.note.channel, 1);
    KEEL_CHECK_EQ(out[0].noteOn.note.key, 60);
    KEEL_CHECK_NEAR(out[0].noteOn.tuning, 12.0f, 1e-4f);
    KEEL_CHECK(decoder.sounding(1, 60));

    // Later bend on the channel addresses every note on it (key wildcard).
    KEEL_REQUIRE_EQ(decoder.decode(message(0xE1, 0x00, 0x40), 8, out), 1u);
    KEEL_CHECK(out[0].kind == EventKind::NoteExpression);
    KEEL_CHECK(out[0].expression.kind == ExpressionKind::Tuning);
    KEEL_CHECK_EQ(out[0].expression.note.channel, 1);
    KEEL_CHECK_EQ(out[0].expression.note.key, NoteId::kAny);
    KEEL_CHECK_NEAR(out[0].expression.value, 0.0, 1e-4);

    KEEL_REQUIRE_EQ(decoder.decode(message(0xD1, 100, 0, 2), 9, out), 1u);
    KEEL_CHECK(out[0].expression.kind == ExpressionKind::Pressure);
    KEEL_CHECK_NEAR(out[0].expression.value, 100.0 / 127.0, 1e-6);
    KEEL_REQUIRE_EQ(decoder.decode(message(0xB1, 74, 64), 9, out), 1u);
    KEEL_CHECK(out[0].expression.kind == ExpressionKind::Brightness);
    KEEL_CHECK_EQ(decoder.decode(message(0xB1, 1, 64), 9, out), 0u); // other controllers pass through

    // Master-channel bend (range 2) fans out to the sounding member channels only, adding to theirs.
    KEEL_REQUIRE_EQ(decoder.decode(message(0x92, 64, 100), 10, out), 1u); // a second note on channel 2
    KEEL_REQUIRE_EQ(decoder.decode(message(0xE0, 0x00, 0x60), 11, out), 2u); // +1 semitone on the master
    KEEL_CHECK_EQ(out[0].expression.note.channel, 1);
    KEEL_CHECK_NEAR(out[0].expression.value, 1.0, 1e-4);
    KEEL_CHECK_EQ(out[1].expression.note.channel, 2);
    KEEL_CHECK_NEAR(out[1].expression.value, 1.0, 1e-4);
    KEEL_REQUIRE_EQ(decoder.decode(message(0xE1, 0x00, 0x50), 12, out), 1u); // member +12 plus master +1
    KEEL_CHECK_NEAR(out[0].expression.value, 13.0, 1e-4);

    // Note off releases the channel: further bends address nothing.
    KEEL_REQUIRE_EQ(decoder.decode(message(0x81, 60, 0), 13, out), 1u);
    KEEL_CHECK(out[0].kind == EventKind::NoteOff);
    KEEL_CHECK_FALSE(decoder.sounding(1, 60));
    KEEL_CHECK_EQ(decoder.decode(message(0xE1, 0x00, 0x40), 14, out), 0u);
    KEEL_REQUIRE_EQ(decoder.decode(message(0xE0, 0x00, 0x40), 15, out), 1u); // only channel 2 sounds now

    // Notes on the master channel and messages outside the zone are not MPE.
    KEEL_CHECK_EQ(decoder.decode(message(0x90, 60, 100), 0, out), 0u);
    mpe::Decoder upper;
    upper.configure(mpe::Config::upperZone(3)); // members 12..14, master 15
    KEEL_CHECK(upper.config().upper.isMember(12));
    KEEL_CHECK_FALSE(upper.config().upper.isMember(11));
    KEEL_CHECK_EQ(upper.decode(message(0x91, 60, 100), 0, out), 0u);
    KEEL_REQUIRE_EQ(upper.decode(message(0x9E, 60, 100), 0, out), 1u);
    KEEL_CHECK_EQ(out[0].noteOn.note.channel, 14);

    upper.reset();
    KEEL_CHECK_FALSE(upper.sounding(14, 60));
}

KEEL_TEST(events_codecs_are_realtime_safe) {
    const midi1::DecodeOptions options;
    mpe::Decoder decoder;
    decoder.configure(mpe::Config::lowerZone(15));
    std::array<Event, mpe::Decoder::kMaxFanOut> out{};
    Event event;
    Midi1Message encoded;
    UmpMessage packetOut;
    const ump::DecodeOptions umpOptions;
    uint32_t produced = 0;
    KEEL_CHECK_REALTIME_SAFE("midi1, ump and mpe codecs", [&]() noexcept {
        produced += midi1::decode(message(0x90, 60, 100), 0, options, event) ? 1u : 0u;
        produced += midi1::encode(event, 2.0f, encoded) ? 1u : 0u;
        produced += ump::encode(event, 0, umpOptions, packetOut) ? 1u : 0u;
        produced += ump::decode(packetOut, 0, umpOptions, event) ? 1u : 0u;
        produced += decoder.decode(message(0x91, 60, 100), 0, out);
        produced += decoder.decode(message(0xE0, 0, 0x60), 0, out);
    });
    KEEL_CHECK_EQ(produced, 6u);
}
