// Event stream insertion and ordering, and codec throughput (ROADMAP M2 benchmarks).

#include <keel/bench/bench.hpp>
#include <keel/events/midi1.hpp>
#include <keel/events/stream.hpp>
#include <keel/events/ump.hpp>

using namespace keel;
using namespace keel::events;
using keel::base::NonRealtime;

namespace {

constexpr uint32_t kEvents = 256;

struct Fixture {
    NonRealtime nrt;
    Stream stream;
    Fixture() : stream(nrt, kEvents) {}
};

} // namespace

KEEL_BENCH(events_stream_push_256_in_order) {
    Fixture f;
    const NoteId note{.channel = 0, .key = 60};
    state.setItems(kEvents);
    state.measure([&]() noexcept {
        f.stream.clear();
        for (uint32_t i = 0; i < kEvents; ++i) {
            static_cast<void>(f.stream.push(Event::makeNoteOn(i * 2, note, 0.5f)));
        }
        bench::doNotOptimize(f.stream.size());
    });
}

KEEL_BENCH(events_stream_push_256_reverse_order) {
    Fixture f;
    const NoteId note{.channel = 0, .key = 60};
    state.setItems(kEvents);
    state.measure([&]() noexcept {
        f.stream.clear();
        for (uint32_t i = 0; i < kEvents; ++i) {
            static_cast<void>(f.stream.push(Event::makeNoteOn((kEvents - i) * 2, note, 0.5f)));
        }
        bench::doNotOptimize(f.stream.size());
    });
}

KEEL_BENCH(events_stream_range_lookup_16_segments) {
    Fixture f;
    const NoteId note{.channel = 0, .key = 60};
    for (uint32_t i = 0; i < kEvents; ++i) {
        static_cast<void>(f.stream.push(Event::makeNoteOn(i * 2, note, 0.5f)));
    }
    state.setItems(16);
    state.measure([&]() noexcept {
        uint32_t total = 0;
        for (uint32_t s = 0; s < 16; ++s) {
            total += static_cast<uint32_t>(f.stream.inRange(s * 32, (s + 1) * 32).size());
        }
        bench::doNotOptimize(total);
    });
}

KEEL_BENCH(events_midi1_decode_note_on) {
    const midi1::DecodeOptions options;
    const Midi1Message message{{0x90, 60, 100}, 3, 0};
    Event event;
    state.measure([&]() noexcept {
        bench::doNotOptimize(midi1::decode(message, 0, options, event));
        bench::doNotOptimize(event.noteOn.velocity);
    });
}

KEEL_BENCH(events_ump_decode_note_on_with_pitch) {
    const ump::DecodeOptions options;
    UmpMessage packet;
    packet.words[0] = 0x40903C03u;
    packet.words[1] = (0x8000u << 16) | static_cast<uint32_t>(60.5f * 512.0f);
    packet.wordCount = 2;
    Event event;
    state.measure([&]() noexcept {
        bench::doNotOptimize(ump::decode(packet, 0, options, event));
        bench::doNotOptimize(event.noteOn.tuning);
    });
}
