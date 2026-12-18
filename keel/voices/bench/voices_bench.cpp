// Voice pool costs: allocation storms and the note-to-voice path with unison.

#include <keel/bench/bench.hpp>
#include <keel/voices/pool.hpp>

using namespace keel;
using namespace keel::voices;

namespace {

events::Event noteOn(std::int16_t key) {
    events::NoteId id;
    id.port = 0;
    id.channel = 0;
    id.key = key;
    return events::Event::makeNoteOn(0, id, 0.8f);
}

events::Event noteOff(std::int16_t key) {
    events::NoteId id;
    id.port = 0;
    id.channel = 0;
    id.key = key;
    return events::Event::makeNoteOff(0, id, 0.5f);
}

} // namespace

KEEL_BENCH(voices_storm_64_notes_on_off_16_voices) {
    const base::NonRealtime nrt;
    Pool pool;
    Pool::Config config;
    config.capacity = 16;
    pool.configure(nrt, config);
    state.setItems(64);
    state.measure([&]() noexcept {
        for (std::int16_t k = 0; k < 64; ++k) {
            static_cast<void>(pool.handle(noteOn(static_cast<std::int16_t>(36 + k)), 0));
        }
        static_cast<void>(pool.tick(0));
        for (std::int16_t k = 0; k < 64; ++k) {
            static_cast<void>(pool.handle(noteOff(static_cast<std::int16_t>(36 + k)), 1));
        }
        static_cast<void>(pool.tick(1));
        for (std::uint32_t v = 0; v < 16; ++v) {
            pool.finished(v);
        }
    });
}

KEEL_BENCH(voices_unison_4_note_64_voices) {
    const base::NonRealtime nrt;
    Pool pool;
    Pool::Config config;
    config.capacity = 64;
    config.unison = 4;
    config.detuneCents = 15.0f;
    config.stereoSpread = 0.8f;
    pool.configure(nrt, config);
    std::int16_t key = 40;
    state.setItems(1);
    std::int64_t tick = 0;
    state.measure([&]() noexcept {
        static_cast<void>(pool.handle(noteOn(key), tick));
        static_cast<void>(pool.tick(tick));
        static_cast<void>(pool.handle(noteOff(key), tick + 1));
        static_cast<void>(pool.tick(tick + 1));
        for (std::uint32_t i = 0; i < 4; ++i) {
            pool.finished(pool.startedVoice(i) == Allocator::kNone ? 0 : pool.startedVoice(i));
        }
        tick += 2;
        key = static_cast<std::int16_t>(key >= 100 ? 40 : key + 1);
    });
}
