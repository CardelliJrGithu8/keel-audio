// NoteId addressing, the Event union, the frame-ordered Stream and what a full one drops (ADR-0006).

#include <keel/events/event.hpp>
#include <keel/events/midi1.hpp>
#include <keel/events/stream.hpp>
#include <keel/events/transport.hpp>
#include <keel/events/ump.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <cstdio>
#include <string>
#include <type_traits>
#include <vector>

using namespace keel;
using namespace keel::events;
using keel::base::NonRealtime;

KEEL_TEST(events_note_id_matching_follows_wildcard_rules) {
    const NoteId concrete{.id = 7, .port = 0, .channel = 3, .key = 60};
    KEEL_CHECK(NoteId{}.matches(concrete));                                  // all wildcards
    KEEL_CHECK((NoteId{.id = 7}).matches(concrete));
    KEEL_CHECK_FALSE((NoteId{.id = 8}).matches(concrete));
    KEEL_CHECK((NoteId{.channel = 3, .key = 60}).matches(concrete));
    KEEL_CHECK_FALSE((NoteId{.channel = 4, .key = 60}).matches(concrete));
    KEEL_CHECK_FALSE((NoteId{.key = 61}).matches(concrete));
    KEEL_CHECK((NoteId{.port = 0}).matches(concrete));
    KEEL_CHECK_FALSE((NoteId{.port = 1}).matches(concrete));

    // A note without a host id cannot be addressed by id.
    const NoteId unidentified{.channel = 3, .key = 60};
    KEEL_CHECK_FALSE((NoteId{.id = 7}).matches(unidentified));
    KEEL_CHECK((NoteId{.key = 60}).matches(unidentified));

    KEEL_CHECK(NoteId::isGenerated(NoteId::kGeneratedBase));
    KEEL_CHECK_FALSE(NoteId::isGenerated(12345));
    KEEL_CHECK(concrete.hasId());
    KEEL_CHECK_FALSE(unidentified.hasId());
}

KEEL_TEST(events_event_union_carries_each_kind) {
    static_assert(std::is_trivially_copyable_v<Event>);
    const NoteId note{.id = 1, .channel = 0, .key = 64};

    const Event on = Event::makeNoteOn(10, note, 0.75f, 0.5f, 100);
    KEEL_CHECK(on.kind == EventKind::NoteOn);
    KEEL_CHECK_EQ(on.frame, 10u);
    KEEL_CHECK(on.noteOn.note == note);
    KEEL_CHECK_EQ(on.noteOn.velocity, 0.75f);
    KEEL_CHECK_EQ(on.noteOn.tuning, 0.5f);
    KEEL_CHECK_EQ(on.noteOn.length, 100u);
    KEEL_REQUIRE(on.noteId() != nullptr);
    KEEL_CHECK(*on.noteId() == note);
    KEEL_CHECK(on.isNoteEvent());

    const Event off = Event::makeNoteOff(11, note, 0.25f);
    KEEL_CHECK(off.kind == EventKind::NoteOff);
    KEEL_CHECK_EQ(off.noteOff.velocity, 0.25f);
    KEEL_CHECK(Event::makeNoteChoke(0, note).kind == EventKind::NoteChoke);
    KEEL_CHECK(Event::makeNoteEnd(0, note).kind == EventKind::NoteEnd);

    const Event expression = Event::makeExpression(12, note, ExpressionKind::Brightness, 0.4);
    KEEL_CHECK(expression.expression.kind == ExpressionKind::Brightness);
    KEEL_CHECK_EQ(expression.expression.value, 0.4);

    const Event value = Event::makeParamValue(13, 0xABCDu, 440.0);
    KEEL_CHECK(value.kind == EventKind::ParamValue);
    KEEL_CHECK_EQ(value.param.paramId, 0xABCDu);
    KEEL_CHECK(value.param.note == NoteId{});
    KEEL_CHECK_FALSE(value.isNoteEvent());
    KEEL_REQUIRE(value.noteId() != nullptr); // addressed parameter events carry a (wildcard) address

    const Event midi = Event::makeMidi1(14, 0xB0, 74, 100, 3, 2);
    KEEL_CHECK(midi.kind == EventKind::Midi1);
    KEEL_CHECK_EQ(midi.midi1.status(), 0xB0);
    KEEL_CHECK_EQ(midi.midi1.channel(), 0);
    KEEL_CHECK_EQ(midi.midi1.port, 2);
    KEEL_CHECK(midi.noteId() == nullptr);

    UmpMessage packet;
    packet.words[0] = 0x40903C00u;
    packet.wordCount = 2;
    const Event ump = Event::makeUmp(15, packet);
    KEEL_CHECK_EQ(ump.ump.messageType(), 4);
    KEEL_CHECK_EQ(ump.ump.group(), 0);

    Transport transport;
    transport.hasTempo = true;
    transport.bpm = 120.0;
    const Event moving = Event::makeTransport(0, transport);
    KEEL_CHECK(moving.kind == EventKind::Transport);
    KEEL_CHECK_EQ(moving.transport.bpm, 120.0);
    KEEL_CHECK_NEAR(transport.ppqPerFrame(48000.0), 2.0 / 48000.0, 1e-12);
    KEEL_CHECK_EQ(Transport{}.ppqPerFrame(48000.0), 0.0);

    KEEL_CHECK(toString(EventKind::NoteOn) != nullptr);
    KEEL_CHECK(toString(ExpressionKind::Pressure) != nullptr);
}

KEEL_TEST(events_stream_orders_by_frame_and_keeps_arrival_order_at_equal_frames) {
    const NonRealtime nrt;
    Stream stream(nrt, 8);
    const NoteId a{.key = 60};
    const NoteId b{.key = 62};
    KEEL_CHECK(stream.push(Event::makeNoteOn(20, a, 1.0f)));
    KEEL_CHECK(stream.push(Event::makeNoteOn(5, b, 1.0f)));
    KEEL_CHECK(stream.push(Event::makeNoteOff(20, a, 0.5f)));  // same frame as the first: stays after it
    KEEL_CHECK(stream.push(Event::makeNoteOn(20, b, 0.5f)));
    KEEL_CHECK(stream.push(Event::makeNoteOff(5, b, 0.5f)));
    KEEL_REQUIRE_EQ(stream.size(), 5u);

    KEEL_CHECK_EQ(stream[0].frame, 5u);
    KEEL_CHECK(stream[0].kind == EventKind::NoteOn);
    KEEL_CHECK_EQ(stream[1].frame, 5u);
    KEEL_CHECK(stream[1].kind == EventKind::NoteOff);
    KEEL_CHECK_EQ(stream[2].frame, 20u);
    KEEL_CHECK(stream[2].kind == EventKind::NoteOn);
    KEEL_CHECK_EQ(stream[2].noteOn.note.key, 60);
    KEEL_CHECK(stream[3].kind == EventKind::NoteOff);
    KEEL_CHECK(stream[4].kind == EventKind::NoteOn);
    KEEL_CHECK_EQ(stream[4].noteOn.note.key, 62);
    KEEL_CHECK(stream[2].sequence < stream[3].sequence);
    KEEL_CHECK(stream[3].sequence < stream[4].sequence);

    // Half-open ranges.
    KEEL_CHECK_EQ(stream.inRange(0, 5).size(), 0u);
    KEEL_CHECK_EQ(stream.inRange(0, 6).size(), 2u);
    KEEL_CHECK_EQ(stream.inRange(5, 20).size(), 2u);
    KEEL_CHECK_EQ(stream.inRange(5, 21).size(), 5u);
    KEEL_CHECK_EQ(stream.inRange(20, 21).size(), 3u);
    KEEL_CHECK_EQ(stream.lowerBound(21), 5u);
    KEEL_CHECK_EQ(stream.lowerBound(0), 0u);

    // Iteration covers everything in order.
    Frames previous = 0;
    uint32_t count = 0;
    for (const Event& event : stream) {
        KEEL_CHECK(event.frame >= previous);
        previous = event.frame;
        ++count;
    }
    KEEL_CHECK_EQ(count, 5u);

    stream.rebase(6);
    KEEL_CHECK_EQ(stream.size(), 3u);
    KEEL_CHECK_EQ(stream[0].frame, 14u);
    stream.clear();
    KEEL_CHECK(stream.empty());
}

KEEL_TEST(events_stream_drops_and_counts_on_overflow_without_blocking) {
    const NonRealtime nrt;
    Stream stream(nrt, 3);
    const NoteId note{.key = 60};
    KEEL_CHECK(stream.push(Event::makeNoteOn(0, note, 1.0f)));
    KEEL_CHECK(stream.push(Event::makeNoteOn(1, note, 1.0f)));
    KEEL_CHECK(stream.push(Event::makeNoteOn(2, note, 1.0f)));
    KEEL_CHECK_FALSE(stream.push(Event::makeNoteOn(3, note, 1.0f)));
    KEEL_CHECK_FALSE(stream.push(Event::makeNoteOn(0, note, 1.0f)));
    KEEL_CHECK_EQ(stream.size(), 3u);
    KEEL_CHECK_EQ(stream.dropped(), 2u);
    stream.resetDropped();
    KEEL_CHECK_EQ(stream.dropped(), 0u);
    KEEL_CHECK_EQ(stream.capacity(), 3u);
}

KEEL_TEST(events_stream_push_and_lookup_are_realtime_safe) {
    const NonRealtime nrt;
    Stream stream(nrt, 64);
    const NoteId note{.key = 60};
    uint32_t found = 0;
    KEEL_CHECK_REALTIME_SAFE("stream push and range lookup", [&]() noexcept {
        for (uint32_t i = 0; i < 40; ++i) {
            static_cast<void>(stream.push(Event::makeNoteOn((i * 7) % 64, note, 1.0f)));
        }
        found = static_cast<uint32_t>(stream.inRange(8, 40).size());
        stream.clear();
    });
    KEEL_CHECK(found > 0);
}

// ---- A full stream: releases first ------------------------------------------------------------------

namespace {

UmpMessage packet(uint32_t word0, uint8_t wordCount, uint32_t word1 = 0) {
    UmpMessage p;
    p.words[0] = word0;
    p.words[1] = word1;
    p.wordCount = wordCount;
    return p;
}

} // namespace

KEEL_TEST(events_release_class_is_what_ends_sound_in_every_encoding) {
    const NoteId note{.channel = 2, .key = 60};

    KEEL_CHECK(isRelease(Event::makeNoteOff(0, note)));
    KEEL_CHECK(isRelease(Event::makeNoteChoke(0, note)));
    KEEL_CHECK(isRelease(Event::makeMidi1(0, 0x82, 60, 64, 3)));
    KEEL_CHECK(isRelease(Event::makeMidi1(0, 0x92, 60, 0, 3))); // a note on at velocity 0 is a note off
    KEEL_CHECK(isRelease(Event::makeMidi1(0, 0xB2, midi1::kAllSoundOff, 0, 3)));
    KEEL_CHECK(isRelease(Event::makeMidi1(0, 0xB2, midi1::kAllNotesOff, 0, 3)));
    // The same messages in a UMP: MIDI 1.0 channel voice (type 2, one word) and MIDI 2.0 (type 4).
    KEEL_CHECK(isRelease(Event::makeUmp(0, packet(0x20823C40u, 1))));
    KEEL_CHECK(isRelease(Event::makeUmp(0, packet(0x20923C00u, 1))));
    KEEL_CHECK(isRelease(Event::makeUmp(0, packet(0x20B27B00u, 1))));
    KEEL_CHECK(isRelease(Event::makeUmp(0, packet(0x40823C00u, 2, 0x80000000u))));
    KEEL_CHECK(isRelease(Event::makeUmp(0, packet(0x40B27800u, 2))));
    KEEL_CHECK(isRelease(Event::makeUmp(0, packet(0x40B27B00u, 2))));

    KEEL_CHECK_FALSE(isRelease(Event::makeNoteOn(0, note, 1.0f)));
    KEEL_CHECK_FALSE(isRelease(Event::makeNoteEnd(0, note))); // a report of a voice already finished
    KEEL_CHECK_FALSE(isRelease(Event::makeExpression(0, note, ExpressionKind::Pressure, 0.0)));
    KEEL_CHECK_FALSE(isRelease(Event::makeParamValue(0, 1u, 0.0)));
    KEEL_CHECK_FALSE(isRelease(Event::makeParamModulation(0, 1u, 0.0)));
    KEEL_CHECK_FALSE(isRelease(Event::makeTransport(0, Transport{})));
    KEEL_CHECK_FALSE(isRelease(Event::makeSysex(0, 0, 4)));
    KEEL_CHECK_FALSE(isRelease(Event::makeMidi1(0, 0x92, 60, 100, 3)));
    KEEL_CHECK_FALSE(isRelease(Event::makeMidi1(0, 0xB2, 121, 0, 3))); // reset all controllers
    KEEL_CHECK_FALSE(isRelease(Event::makeMidi1(0, 0xB2, 64, 0, 3)));  // sustain lifted: left out on purpose
    KEEL_CHECK_FALSE(isRelease(Event::makeMidi1(0, 0xB2, 1, 0, 3)));
    KEEL_CHECK_FALSE(isRelease(Event::makeMidi1(0, 0xD2, 0, 0, 2)));
    KEEL_CHECK_FALSE(isRelease(Event::makeMidi1(0, 0xF8, 0, 0, 1)));
    KEEL_CHECK_FALSE(isRelease(Event::makeMidi1(0, 0x82, 60, 0, 2))); // incomplete messages are not
    KEEL_CHECK_FALSE(isRelease(Event::makeMidi1(0, 0x92, 60, 0, 2)));
    KEEL_CHECK_FALSE(isRelease(Event::makeUmp(0, packet(0x40923C00u, 2, 0)))); // MIDI 2.0: velocity 0 is a note on
    KEEL_CHECK_FALSE(isRelease(Event::makeUmp(0, packet(0x40B20100u, 2))));
    KEEL_CHECK_FALSE(isRelease(Event::makeUmp(0, packet(0x20923C40u, 1))));
    KEEL_CHECK_FALSE(isRelease(Event::makeUmp(0, packet(0x20823C40u, 2)))); // word count wrong for the type
    KEEL_CHECK_FALSE(isRelease(Event::makeUmp(0, packet(0x10F80000u, 1))));
}

namespace {

/// The overflow rule events::Stream had until 2026-09-23: a full stream refuses whatever arrives.
/// Kept as a subject so that the flood checks below are seen to fail on every run, not only on the
/// afternoon they were written (docs/TESTING.md, "Fault injection stays in the suite"). Below its
/// capacity it is the real Stream.
class RefusesWhenFull {
public:
    RefusesWhenFull(const NonRealtime& nrt, uint32_t capacity) : stream_(nrt, capacity) {}

    bool push(const Event& event) noexcept {
        if (stream_.size() >= stream_.capacity()) {
            ++refused_;
            return false;
        }
        return stream_.push(event);
    }
    [[nodiscard]] uint32_t size() const noexcept { return stream_.size(); }
    [[nodiscard]] uint64_t dropped() const noexcept { return stream_.dropped() + refused_; }
    [[nodiscard]] const Event& operator[](uint32_t index) const noexcept { return stream_[index]; }

private:
    Stream stream_;
    uint64_t refused_ = 0;
};

/// What a flooded block left in a stream: the values the log prints, whatever the checks decide.
struct Flood {
    uint32_t releasesAdmitted = 0;
    uint32_t size = 0;
    uint64_t dropped = 0;
    uint32_t sweepKept = 0;  ///< sweep values still in place, from the first
    uint32_t chordInOrder = 0;
};

constexpr uint32_t kFloodCapacity = 256;
constexpr uint32_t kChord = 24;

/// A dense block in the order a CLAP host delivers one, time order: a mod-wheel sweep, one value
/// every two frames, that fills the stream; then a 24-note chord released at frame 3000 and an All
/// Notes Off at 3001. Everything that ends the block's sound arrives after the stream is full.
///
/// The checks are the policy. Every release is admitted; each costs the newest sweep value, which
/// is counted as the drop; what is left of the sweep is its first values, untouched and in order;
/// the chord follows in key order, which is its arrival order at one frame; the All Notes Off is
/// last.
template <class Subject>
Flood floodThenRelease(keel::testing::Context& ctx, Subject& stream) {
    for (uint32_t i = 0; i < kFloodCapacity; ++i) {
        static_cast<void>(
            stream.push(Event::makeMidi1(16 + 2 * i, midi1::kControlChange, 1, static_cast<uint8_t>(i & 0x7Fu), 3)));
    }
    Flood flood;
    for (uint32_t k = 0; k < kChord; ++k) {
        const NoteId key{.channel = 0, .key = static_cast<int16_t>(48 + k)};
        flood.releasesAdmitted += stream.push(Event::makeNoteOff(3000, key)) ? 1u : 0u;
    }
    flood.releasesAdmitted +=
        stream.push(Event::makeMidi1(3001, midi1::kControlChange, midi1::kAllNotesOff, 0, 3)) ? 1u : 0u;
    flood.size = stream.size();
    flood.dropped = stream.dropped();

    const uint32_t sweepLeft = kFloodCapacity - (kChord + 1);
    for (uint32_t i = 0; i < sweepLeft && i < flood.size; ++i) {
        const Event& event = stream[i];
        if (event.kind == EventKind::Midi1 && event.frame == 16 + 2 * i && event.midi1.bytes[1] == 1 &&
            static_cast<uint32_t>(event.midi1.bytes[2]) == (i & 0x7Fu)) {
            ++flood.sweepKept;
        }
    }
    for (uint32_t k = 0; k < kChord && sweepLeft + k < flood.size; ++k) {
        const Event& event = stream[sweepLeft + k];
        if (event.kind == EventKind::NoteOff && event.frame == 3000 &&
            event.noteOff.note.key == 48 + static_cast<int>(k) &&
            (k == 0 || stream[sweepLeft + k - 1].sequence < event.sequence)) {
            ++flood.chordInOrder;
        }
    }
    const uint32_t releasesAdmitted = flood.releasesAdmitted;
    KEEL_CHECK_EQ(releasesAdmitted, kChord + 1);
    KEEL_CHECK_EQ(flood.size, kFloodCapacity);
    KEEL_CHECK_EQ(flood.dropped, uint64_t{kChord + 1});
    KEEL_CHECK_EQ(flood.sweepKept, sweepLeft);
    KEEL_CHECK_EQ(flood.chordInOrder, kChord);
    const Event& last = stream[flood.size - 1];
    KEEL_CHECK(last.kind == EventKind::Midi1 && last.frame == 3001 && last.midi1.bytes[1] == midi1::kAllNotesOff);
    return flood;
}

void show(const char* what, const Flood& flood) {
    std::printf("    %s: %u of %u releases admitted, %llu dropped, %u of %u sweep values kept, "
                "chord in order %u of %u\n",
                what, flood.releasesAdmitted, kChord + 1, static_cast<unsigned long long>(flood.dropped),
                flood.sweepKept, kFloodCapacity - (kChord + 1), flood.chordInOrder, kChord);
}

} // namespace

KEEL_TEST(events_stream_full_of_controllers_still_admits_a_released_chord_and_all_notes_off) {
    const NonRealtime nrt;
    Stream stream(nrt, kFloodCapacity);
    show("events::Stream, capacity 256", floodThenRelease(ctx, stream));

    // The rule it replaced fails the same checks, and on the release it refused, not some other one.
    RefusesWhenFull refusing(nrt, kFloodCapacity);
    keel::testing::Context probe{keel::testing::Context::kSilent};
    show("refuse when full, capacity 256", floodThenRelease(probe, refusing));
    KEEL_CHECK(probe.failures() > 0);
    KEEL_CHECK(probe.caught().find("releasesAdmitted") != std::string::npos);
}

KEEL_TEST(events_stream_full_of_releases_refuses_the_next_release_and_counts_it) {
    const NonRealtime nrt;
    Stream stream(nrt, 4);
    for (uint32_t k = 0; k < 4; ++k) {
        KEEL_CHECK(stream.push(Event::makeNoteOff(k, NoteId{.key = static_cast<int16_t>(60 + k)})));
    }
    KEEL_CHECK_FALSE(stream.push(Event::makeNoteOff(0, NoteId{.key = 64})));
    KEEL_CHECK_FALSE(stream.push(Event::makeMidi1(1, midi1::kControlChange, midi1::kAllSoundOff, 0, 3)));
    KEEL_CHECK_FALSE(stream.push(Event::makeNoteOn(2, NoteId{.key = 65}, 1.0f)));
    KEEL_CHECK_EQ(stream.size(), 4u);
    KEEL_CHECK_EQ(stream.dropped(), 3u);
    for (uint32_t i = 0; i < stream.size(); ++i) {
        KEEL_CHECK(stream[i].kind == EventKind::NoteOff);
        KEEL_CHECK_EQ(stream[i].noteOff.note.key, static_cast<int16_t>(60 + i)); // no release displaced another
    }
}

namespace {

/// The arrival index a trial event below carries in its payload.
uint32_t arrivalOf(const Event& event) {
    switch (event.kind) {
    case EventKind::NoteOn:
        return static_cast<uint32_t>(event.noteOn.note.id);
    case EventKind::NoteOff:
        return static_cast<uint32_t>(event.noteOff.note.id);
    case EventKind::NoteChoke:
        return static_cast<uint32_t>(event.noteRef.note.id);
    case EventKind::NoteExpression:
        return static_cast<uint32_t>(event.expression.note.id);
    case EventKind::ParamValue:
        return event.param.paramId;
    case EventKind::Midi1:
        return event.midi1.port;
    default:
        return 0xFFFFFFFFu;
    }
}

/// One of eight shapes, tagged with its arrival index: 0 to 3 are releases (note off, choke, raw
/// note off, All Notes Off), 4 to 7 are not (note on, tuning, parameter value, mod wheel).
Event trialEvent(uint32_t shape, Frames frame, uint32_t index) {
    const NoteId note{.id = static_cast<int32_t>(index), .channel = 0, .key = 60};
    const auto port = static_cast<uint16_t>(index);
    switch (shape) {
    case 0:
        return Event::makeNoteOff(frame, note);
    case 1:
        return Event::makeNoteChoke(frame, note);
    case 2:
        return Event::makeMidi1(frame, midi1::kNoteOff, 60, 0, 3, port);
    case 3:
        return Event::makeMidi1(frame, midi1::kControlChange, midi1::kAllNotesOff, 0, 3, port);
    case 4:
        return Event::makeNoteOn(frame, note, 1.0f);
    case 5:
        return Event::makeExpression(frame, note, ExpressionKind::Tuning, 0.5);
    case 6:
        return Event::makeParamValue(frame, index, 0.25);
    default:
        return Event::makeMidi1(frame, midi1::kControlChange, 1, 64, 3, port);
    }
}

} // namespace

// The policy stated as what a stream filled from empty keeps, checked against that statement for
// random arrival orders: frames 0..7 so that ties and out-of-order arrivals are the rule, and every
// mix from no releases to nothing else. Kept: the first releases to arrive, up to the capacity,
// then the first others to arrive in the room left, in frame order and arrival order within a
// frame. A push returns true when its event got in, even if a later release displaced it.
KEEL_TEST(events_stream_keeps_the_first_releases_then_the_first_others_in_any_arrival_order) {
    const NonRealtime nrt;
    uint32_t seed = 0x2545F491u;
    auto next = [&seed]() noexcept {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        return seed;
    };
    constexpr uint32_t kTrials = 2000;
    uint32_t overfull = 0;
    uint32_t displacements = 0;
    uint32_t wrongTrials = 0;
    for (uint32_t trial = 0; trial < kTrials; ++trial) {
        const uint32_t capacity = 1 + next() % 16;
        const uint32_t pushes = next() % (3 * capacity + 1);
        const uint32_t releaseQuarters = next() % 5; // 0 of 4 shapes drawn are releases .. 4 of 4
        Stream stream(nrt, capacity);
        std::vector<Event> sent;
        std::vector<bool> release;
        std::vector<bool> admitted;
        for (uint32_t i = 0; i < pushes; ++i) {
            const bool isReleaseShape = next() % 4 < releaseQuarters;
            const uint32_t shape = isReleaseShape ? next() % 4 : 4 + next() % 4;
            sent.push_back(trialEvent(shape, next() % 8, i));
            release.push_back(isReleaseShape);
            admitted.push_back(stream.push(sent.back()));
        }

        uint32_t releases = 0;
        for (const bool r : release) {
            releases += r ? 1u : 0u;
        }
        const uint32_t releasesKept = std::min(releases, capacity);
        const uint32_t othersKept = std::min(pushes - releases, capacity - releasesKept);
        std::vector<Event> kept;
        bool right = true;
        uint32_t releaseRank = 0;
        uint32_t otherRank = 0;
        for (uint32_t i = 0; i < pushes; ++i) {
            const uint32_t rank = release[i] ? releaseRank++ : otherRank++;
            if (rank < (release[i] ? releasesKept : othersKept)) {
                kept.push_back(sent[i]);
            }
            // A release gets in while fewer than `capacity` releases came before it; anything else
            // only while there is room.
            const bool expected = release[i] ? rank < capacity : i < capacity;
            right = right && static_cast<bool>(admitted[i]) == expected;
            displacements += release[i] && i >= capacity && admitted[i] ? 1u : 0u;
        }
        std::stable_sort(kept.begin(), kept.end(), [](const Event& a, const Event& b) { return a.frame < b.frame; });

        right = right && stream.size() == kept.size();
        for (uint32_t j = 0; right && j < stream.size(); ++j) {
            right = stream[j].frame == kept[j].frame && arrivalOf(stream[j]) == arrivalOf(kept[j]);
        }
        const uint64_t drops = pushes > capacity ? pushes - capacity : 0u;
        right = right && stream.dropped() == drops;
        overfull += pushes > capacity ? 1u : 0u;
        wrongTrials += right ? 0u : 1u;
    }
    std::printf("    %u trials, %u overfull, %u releases displaced a held event, %u trials broke the rule\n", kTrials,
                overfull, displacements, wrongTrials);
    KEEL_CHECK_EQ(wrongTrials, 0u);
    KEEL_CHECK(displacements > 0); // the displacement path ran, not only the plain insertion
}

KEEL_TEST(events_stream_admitting_releases_into_a_full_stream_is_realtime_safe) {
    const NonRealtime nrt;
    Stream stream(nrt, 64);
    uint32_t admitted = 0;
    KEEL_CHECK_REALTIME_SAFE("stream displacement on overflow", [&]() noexcept {
        for (uint32_t i = 0; i < 64; ++i) {
            static_cast<void>(stream.push(Event::makeMidi1(i, midi1::kControlChange, 1, 64, 3)));
        }
        // Releases before and after the events they displace, so the shift runs both ways.
        for (uint32_t k = 0; k < 32; ++k) {
            const Frames frame = (k % 2 == 0) ? (k * 5) % 64 : 100 + k;
            admitted += stream.push(Event::makeNoteOff(frame, NoteId{.key = 60})) ? 1u : 0u;
        }
        stream.clear();
    });
    KEEL_CHECK_EQ(admitted, 32u);
}
