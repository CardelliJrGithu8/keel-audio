// Voices: the allocator's contract (retrigger, free slots, stealing per policy, releasing and
// finishing, matching by id and by address), the pool (unison spread, note off and choke,
// expression and pressure routing, MPE channels, freeing, runtime hooks, telemetry, the order of
// events at one tick, a queue that overflows).

#include <keel/mod/matrix.hpp>
#include <keel/mod/runtime.hpp>
#include <keel/params/table.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>
#include <keel/voices/allocator.hpp>
#include <keel/voices/pool.hpp>

#include <cstdio>
#include <vector>

using namespace keel;
using namespace keel::voices;

namespace {

events::NoteId note(std::int16_t key, std::int16_t channel = 0, std::int32_t id = -1, std::int16_t port = 0) {
    events::NoteId n;
    n.id = id;
    n.port = port;
    n.channel = channel;
    n.key = key;
    return n;
}

events::Event on(std::int16_t key, float velocity = 0.8f, std::int16_t channel = 0, std::int32_t id = -1) {
    return events::Event::makeNoteOn(0, note(key, channel, id), velocity);
}

events::Event off(std::int16_t key, std::int16_t channel = 0, std::int32_t id = -1) {
    return events::Event::makeNoteOff(0, note(key, channel, id), 0.3f);
}

const params::Table& table() {
    static const params::Table kTable = [] {
        params::Table::Builder builder;
        builder.group("Voices");
        builder.add(params::Spec{.id = params::Id::of("voices.level"),
                                 .name = "Level",
                                 .shortName = "Lvl",
                                 .unit = "",
                                 .mapping = params::Mapping::linear(0.0f, 1.0f),
                                 .defaultPlain = 0.5f,
                                 .smoothing = {params::Smoothing::None, 0.0f},
                                 .flags = params::Automatable | params::Modulatable});
        return builder.build();
    }();
    return kTable;
}

} // namespace

KEEL_TEST(allocator_retriggers_frees_and_releases_by_identity) {
    Allocator a;
    a.configure(4, StealPolicy::Oldest);
    KEEL_CHECK_EQ(a.capacity(), 4u);
    const std::uint32_t v60 = a.noteOn(note(60));
    const std::uint32_t v62 = a.noteOn(note(62));
    KEEL_CHECK_EQ(v60, 0u);
    KEEL_CHECK_EQ(v62, 1u);
    KEEL_CHECK(a.isHeld(0) && a.isHeld(1) && a.isFree(2));
    KEEL_CHECK_EQ(a.activeCount(), 2u);
    KEEL_CHECK_EQ(a.sequence(0), std::uint64_t{1});
    KEEL_CHECK_EQ(a.noteOn(note(60)), 0u); // retrigger: the same slot, a new sequence
    KEEL_CHECK_EQ(a.sequence(0), std::uint64_t{3});
    KEEL_CHECK_EQ(a.noteOn(note(60), false), 2u); // no retrigger: a fresh slot
    KEEL_CHECK_EQ(a.noteOff(note(60)), 0u);        // the oldest matching held slot
    KEEL_CHECK(a.isReleasing(0) && a.isHeld(2));
    KEEL_CHECK_EQ(a.noteOff(note(60)), 2u);
    KEEL_CHECK_EQ(a.noteOff(note(60)), Allocator::kNone); // nothing held any more
    a.finished(0);
    KEEL_CHECK(a.isFree(0));
    a.finished(1); // held: ignored
    KEEL_CHECK(a.isHeld(1));
    a.release(1);
    KEEL_CHECK(a.isFree(1));
    KEEL_CHECK_EQ(a.activeCount(), 1u);
    // Identity by host id wins over the address when both sides carry one.
    const std::uint32_t byId = a.noteOn(note(64, 0, 7));
    KEEL_CHECK_EQ(a.noteOff(note(99, 5, 7)), byId);
    const std::uint32_t byAddress = a.noteOn(note(65, 3));
    KEEL_CHECK_EQ(a.noteOff(note(65, 3, 42)), byAddress); // the slot has no id: address decides
    // Wildcards in the event address every voice: releaseAll.
    static_cast<void>(a.noteOn(note(70, 1)));
    static_cast<void>(a.noteOn(note(71, 1)));
    static_cast<void>(a.noteOn(note(72, 2)));
    std::vector<std::uint32_t> released;
    a.releaseAll(note(events::NoteId::kAny, 1, -1, events::NoteId::kAny), [&](std::uint32_t slot) noexcept { released.push_back(slot); });
    KEEL_CHECK_EQ(released.size(), std::size_t{2});
    KEEL_CHECK_EQ(a.heldCount(), 1u);
}

KEEL_TEST(allocator_steals_under_each_policy) {
    Allocator a;
    a.configure(2, StealPolicy::Oldest);
    KEEL_CHECK_EQ(a.noteOn(note(60)), 0u);
    KEEL_CHECK_EQ(a.noteOn(note(61)), 1u);
    KEEL_CHECK_EQ(a.noteOn(note(62)), 0u); // the oldest held
    KEEL_CHECK_EQ(a.steals(), std::uint64_t{1});
    KEEL_CHECK_EQ(a.noteOff(note(62)), 0u); // releasing
    KEEL_CHECK_EQ(a.noteOn(note(63)), 0u); // releasing voices are stolen before held ones
    KEEL_CHECK_EQ(a.note(0).key, std::int16_t{63});

    a.configure(2, StealPolicy::LowestNote);
    static_cast<void>(a.noteOn(note(70)));
    static_cast<void>(a.noteOn(note(50)));
    KEEL_CHECK_EQ(a.noteOn(note(60)), 1u); // 50 goes
    a.configure(2, StealPolicy::HighestNote);
    static_cast<void>(a.noteOn(note(70)));
    static_cast<void>(a.noteOn(note(50)));
    KEEL_CHECK_EQ(a.noteOn(note(60)), 0u); // 70 goes

    a.configure(3, StealPolicy::Quietest);
    a.setMinStealAgeTicks(2);
    static_cast<void>(a.noteOn(note(60)));
    static_cast<void>(a.noteOn(note(61)));
    static_cast<void>(a.noteOn(note(62)));
    a.reportLevel(0, 0.9f);
    a.reportLevel(1, 0.1f);
    a.reportLevel(2, 0.5f);
    KEEL_CHECK_EQ(a.noteOn(note(63)), 1u); // every voice is too young: the age filter is dropped, the quietest goes
    a.tick();
    a.tick();
    a.reportLevel(0, 0.9f);
    KEEL_CHECK_EQ(a.noteOn(note(64)), 1u); // old enough: the quietest goes, slot 1 at 0 (note 63's start reset its level)
    a.reportLevel(1, -5.0f);               // negative stores as 0
    KEEL_CHECK_EQ(a.level(1), 0.0f);

    a.configure(3, StealPolicy::RoundRobin);
    KEEL_CHECK_EQ(a.noteOn(note(60)), 0u);
    KEEL_CHECK_EQ(a.noteOff(note(60)), 0u);
    a.finished(0);
    KEEL_CHECK_EQ(a.noteOn(note(61)), 1u); // the next slot after the last start, not the lowest free one
    KEEL_CHECK_EQ(a.noteOn(note(62)), 2u);
    KEEL_CHECK_EQ(a.noteOn(note(63)), 0u); // wraps to the free slot
    KEEL_CHECK_EQ(a.noteOn(note(64)), 1u); // full: the oldest goes

    a.configure(1, StealPolicy::None);
    KEEL_CHECK_EQ(a.noteOn(note(60)), 0u);
    KEEL_CHECK_EQ(a.noteOn(note(61)), Allocator::kNone); // dropped
    KEEL_CHECK_EQ(a.steals(), std::uint64_t{0});
    KEEL_CHECK_EQ(a.noteOn(note(60)), 0u); // a retrigger still works
}

KEEL_TEST(pool_starts_unison_voices_with_spread_and_releases_them_together) {
    const base::NonRealtime nrt;
    Pool pool;
    Pool::Config config;
    config.capacity = 8;
    config.unison = 3;
    config.detuneCents = 20.0f;
    config.stereoSpread = 1.0f;
    pool.configure(nrt, config);
    KEEL_CHECK(pool.handle(on(60, 0.5f), 10)); // queued for tick 10
    KEEL_CHECK_EQ(pool.pendingEvents(), 1u);
    KEEL_CHECK_EQ(pool.tick(9), 0u); // not yet
    KEEL_CHECK_EQ(pool.activeCount(), 0u);
    KEEL_CHECK_EQ(pool.tick(10), 3u);
    KEEL_CHECK_EQ(pool.pendingEvents(), 0u);
    KEEL_CHECK_EQ(pool.startedCount(), 3u);
    KEEL_CHECK_EQ(pool.startedVoice(0), 0u);
    KEEL_CHECK_EQ(pool.startedVoice(1), 1u);
    KEEL_CHECK_EQ(pool.startedVoice(2), 2u);
    KEEL_CHECK_EQ(pool.startedVoice(3), Allocator::kNone);
    KEEL_CHECK_EQ(pool.activeCount(), 3u);
    KEEL_CHECK_NEAR(pool.voice(0).detuneSemitones, -0.1f, 1e-6f);
    KEEL_CHECK_NEAR(pool.voice(1).detuneSemitones, 0.0f, 1e-6f);
    KEEL_CHECK_NEAR(pool.voice(2).detuneSemitones, 0.1f, 1e-6f);
    KEEL_CHECK_NEAR(pool.voice(0).pan, 0.0f, 1e-6f);
    KEEL_CHECK_NEAR(pool.voice(2).pan, 1.0f, 1e-6f);
    KEEL_CHECK_EQ(pool.voice(2).unisonIndex, 2u);
    KEEL_CHECK_EQ(pool.voice(2).unisonCount, 3u);
    KEEL_CHECK_EQ(pool.voice(0).group, pool.voice(2).group);
    KEEL_CHECK(pool.slot(1).active && pool.slot(1).gate);
    KEEL_CHECK_NEAR(pool.slot(1).velocity, 0.5f, 1e-6f);
    KEEL_CHECK_NEAR(pool.slot(1).key, 60.0f, 1e-6f);
    KEEL_CHECK_EQ(pool.slot(1).startTick, std::int64_t{10});
    KEEL_CHECK_EQ(pool.slot(2).sequence, std::uint64_t{3});
    // A second note takes the next three slots; a note off releases exactly its unison voices.
    KEEL_CHECK(pool.handle(on(64), 20));
    KEEL_CHECK_EQ(pool.tick(20), 3u);
    KEEL_CHECK(pool.handle(off(60), 30));
    KEEL_CHECK_EQ(pool.tick(30), 0u);
    KEEL_CHECK(pool.active(0) && !pool.held(0));
    KEEL_CHECK(pool.held(3));
    pool.finished(0);
    pool.finished(3); // held: ignored
    KEEL_CHECK_FALSE(pool.active(0));
    KEEL_CHECK(pool.active(3));
    KEEL_CHECK_EQ(pool.activeCount(), 5u);
    KEEL_CHECK_EQ(pool.notesStarted(), std::uint64_t{2});
    // The next note reuses the freed slot first and then steals (oldest releasing first).
    pool.setUnison(1, 0.0f, 0.0f);
    KEEL_CHECK(pool.handle(on(67), 40));
    KEEL_CHECK(pool.handle(on(68), 40));
    KEEL_CHECK(pool.handle(on(69), 40));
    KEEL_CHECK(pool.handle(on(70), 40));
    KEEL_CHECK_EQ(pool.tick(40), 4u); // four notes landing on one tick, in arrival order
    KEEL_CHECK_EQ(pool.startedVoice(0), 0u);
    KEEL_CHECK_EQ(pool.startedVoice(1), 6u);
    KEEL_CHECK_EQ(pool.startedVoice(2), 7u);
    KEEL_CHECK_EQ(pool.startedVoice(3), 1u); // releasing voice of the first note
    KEEL_CHECK_EQ(pool.startedVoice(4), Allocator::kNone);
    KEEL_CHECK_EQ(pool.steals(), std::uint64_t{1});
    // A voice taken twice within a tick is reported once, holding the later note.
    pool.releaseAll();
    pool.configure(nrt, Pool::Config{1, StealPolicy::Oldest, 1, 0.0f, 0.0f});
    KEEL_CHECK(pool.handle(on(50), 41));
    KEEL_CHECK(pool.handle(on(51), 41));
    KEEL_CHECK_EQ(pool.tick(41), 1u);
    KEEL_CHECK_NEAR(pool.slot(0).key, 51.0f, 1e-6f);
    KEEL_CHECK_EQ(pool.steals(), std::uint64_t{1});
    pool.configure(nrt, config);
    pool.setUnison(1, 0.0f, 0.0f);
    KEEL_CHECK(pool.handle(on(70), 42));
    KEEL_CHECK_EQ(pool.tick(42), 1u);
    KEEL_CHECK_NEAR(pool.voice(1).detuneSemitones, 0.0f, 1e-6f); // unison off now
    pool.releaseAll();
    KEEL_CHECK_EQ(pool.activeCount(), 0u);
}

KEEL_TEST(pool_routes_expression_by_id_and_by_mpe_channel_and_chokes) {
    const base::NonRealtime nrt;
    Pool pool;
    Pool::Config config;
    config.capacity = 4;
    pool.configure(nrt, config);
    KEEL_CHECK(pool.handle(on(60, 0.9f, 1, 100), 0)); // channel 1, host id 100
    KEEL_CHECK(pool.handle(on(64, 0.9f, 2, 101), 0)); // channel 2, host id 101
    KEEL_CHECK(pool.handle(on(67, 0.9f, 2, -1), 0));  // channel 2, no id
    KEEL_CHECK_EQ(pool.tick(0), 3u);
    // By host id: only that voice. Expression waits for its tick (block-plan independence).
    KEEL_CHECK(pool.handle(events::Event::makeExpression(0, note(-1, -1, 100, -1), events::ExpressionKind::Tuning, 3.0), 7));
    KEEL_CHECK_EQ(pool.pendingEvents(), 1u);
    KEEL_CHECK_EQ(pool.tick(6), 0u);
    KEEL_CHECK_NEAR(pool.slot(0).expression[static_cast<int>(events::ExpressionKind::Tuning)], 0.0f, 1e-6f); // not yet
    KEEL_CHECK_EQ(pool.tick(7), 0u);
    KEEL_CHECK_EQ(pool.pendingEvents(), 0u);
    KEEL_CHECK_NEAR(pool.slot(0).expression[static_cast<int>(events::ExpressionKind::Tuning)], 3.0f, 1e-6f);
    KEEL_CHECK_NEAR(pool.slot(1).expression[static_cast<int>(events::ExpressionKind::Tuning)], 0.0f, 1e-6f);
    // By MPE channel (key wildcarded): every voice on that channel.
    KEEL_CHECK(pool.handle(events::Event::makeExpression(0, note(-1, 2, -1, 0), events::ExpressionKind::Pressure, 0.7), 8));
    static_cast<void>(pool.tick(8));
    KEEL_CHECK_NEAR(pool.slot(1).pressure, 0.7f, 1e-6f);
    KEEL_CHECK_NEAR(pool.slot(2).pressure, 0.7f, 1e-6f);
    KEEL_CHECK_NEAR(pool.slot(0).pressure, 0.0f, 1e-6f);
    // Raw channel pressure reaches the channel's voices too.
    KEEL_CHECK(pool.handle(events::Event::makeMidi1(0, 0xD2, 64, 0, 2, 0), 9));
    static_cast<void>(pool.tick(9));
    KEEL_CHECK_NEAR(pool.slot(2).pressure, 64.0f / 127.0f, 1e-6f);
    KEEL_CHECK_FALSE(pool.handle(events::Event::makeMidi1(0, 0xB0, 1, 64, 3, 0), 9)); // controllers are not the pool's
    // Note off by id releases that voice only; by address releases the id-less one.
    KEEL_CHECK(pool.handle(off(60, 1, 100), 10));
    static_cast<void>(pool.tick(10));
    KEEL_CHECK_FALSE(pool.held(0));
    KEEL_CHECK(pool.handle(off(67, 2, -1), 11));
    static_cast<void>(pool.tick(11));
    KEEL_CHECK_FALSE(pool.held(2));
    KEEL_CHECK(pool.held(1));
    // Choke frees at its tick.
    KEEL_CHECK(pool.handle(events::Event::makeNoteChoke(0, note(-1, -1, 101, -1)), 12));
    static_cast<void>(pool.tick(12));
    KEEL_CHECK_FALSE(pool.active(1));
    KEEL_CHECK_EQ(pool.activeCount(), 2u); // the two releasing ones
    KEEL_CHECK_FALSE(pool.handle(events::Event::makeTransport(0, events::Transport{}), 0));
    // Events for one tick land in arrival order: an expression after the note it addresses.
    KEEL_CHECK(pool.handle(on(72, 0.5f, 3, 200), 13));
    KEEL_CHECK(pool.handle(events::Event::makeExpression(0, note(-1, -1, 200, -1), events::ExpressionKind::Tuning, -1.0), 13));
    KEEL_CHECK_EQ(pool.tick(13), 1u);
    KEEL_CHECK_NEAR(pool.slot(pool.startedVoice(0)).expression[static_cast<int>(events::ExpressionKind::Tuning)], -1.0f, 1e-6f);
    // releaseAll forgets what is queued.
    KEEL_CHECK(pool.handle(on(73), 14));
    pool.releaseAll();
    KEEL_CHECK_EQ(pool.pendingEvents(), 0u);
    KEEL_CHECK_EQ(pool.tick(14), 0u);
}

KEEL_TEST(pool_lands_one_ticks_events_in_arrival_order_whatever_their_kinds) {
    // What the host sends at one frame lands in the order it was sent (docs/MODULATION.md §4).
    // Each case below is what that order means; a rule by kind (releases before starts, or the
    // reverse) passes every block-plan comparison, so only cases like these can tell.
    const base::NonRealtime nrt;
    Pool pool;
    Pool::Config config;
    config.capacity = 4;
    pool.configure(nrt, config);
    // Note on, then its note off, at one frame: a note of no length, released and not held.
    KEEL_CHECK(pool.handle(on(60), 10));
    KEEL_CHECK(pool.handle(off(60), 10));
    KEEL_CHECK_EQ(pool.tick(10), 1u);
    KEEL_CHECK(pool.active(0) && !pool.held(0));
    KEEL_CHECK_EQ(pool.allocator().heldCount(), 0u);
    // The same with a host id.
    pool.releaseAll();
    KEEL_CHECK(pool.handle(on(62, 0.8f, 0, 5), 20));
    KEEL_CHECK(pool.handle(off(62, 0, 5), 20));
    KEEL_CHECK_EQ(pool.tick(20), 1u);
    KEEL_CHECK(pool.active(0) && !pool.held(0));
    KEEL_CHECK_EQ(pool.allocator().heldCount(), 0u);
    // Note off, then a note on of the same key, at one frame while it sounds: the voice is
    // released and retriggered, held with a new start.
    pool.releaseAll();
    KEEL_CHECK(pool.handle(on(64), 30));
    KEEL_CHECK_EQ(pool.tick(30), 1u);
    const std::uint64_t first = pool.slot(0).sequence;
    KEEL_CHECK(pool.handle(off(64), 40));
    KEEL_CHECK(pool.handle(on(64), 40));
    KEEL_CHECK_EQ(pool.tick(40), 1u);
    KEEL_CHECK_EQ(pool.startedVoice(0), 0u);
    KEEL_CHECK(pool.held(0));
    KEEL_CHECK(pool.slot(0).sequence > first);
    KEEL_CHECK_EQ(pool.allocator().heldCount(), 1u);
    // A handoff with host ids: the new note's on, then the old note's off, at one frame. The ids
    // keep them apart: the new note holds a voice of its own and the old one is released.
    pool.releaseAll();
    KEEL_CHECK(pool.handle(on(67, 0.8f, 0, 1), 50));
    KEEL_CHECK_EQ(pool.tick(50), 1u);
    KEEL_CHECK(pool.handle(on(67, 0.8f, 0, 2), 60));
    KEEL_CHECK(pool.handle(off(67, 0, 1), 60));
    KEEL_CHECK_EQ(pool.tick(60), 1u);
    KEEL_CHECK_EQ(pool.startedVoice(0), 1u);
    KEEL_CHECK(pool.held(1) && pool.slot(1).note.id == 2);
    KEEL_CHECK(pool.active(0) && !pool.held(0));
    KEEL_CHECK_EQ(pool.allocator().heldCount(), 1u);
    // The same handoff without ids cannot be told from a note of no length on the one voice that
    // holds the key: the new note retriggers it and the off releases it. Cut, not hung.
    pool.releaseAll();
    KEEL_CHECK(pool.handle(on(69), 70));
    KEEL_CHECK_EQ(pool.tick(70), 1u);
    KEEL_CHECK(pool.handle(on(69), 80));
    KEEL_CHECK(pool.handle(off(69), 80));
    KEEL_CHECK_EQ(pool.tick(80), 1u);
    KEEL_CHECK(pool.active(0) && !pool.held(0));
    KEEL_CHECK_EQ(pool.allocator().heldCount(), 0u);
}

KEEL_TEST(pool_overflow_lands_the_oldest_events_early_and_holds_no_voice) {
    // More events than the queue holds, queued before the first tick the way prepareBlock queues
    // a block: 1200 overlapping notes with host ids, note k on at tick k and off at tick k + 3,
    // so each note off arrives after three later note ons. A full queue must land its oldest
    // entries first. Landing the new event at once instead puts the tail's note offs ahead of
    // their own queued note ons, and those voices are held for good.
    const base::NonRealtime nrt;
    Pool pool;
    Pool::Config config;
    config.capacity = 8;
    pool.configure(nrt, config);
    constexpr std::int32_t kNotes = 1200;
    auto key = [](std::int32_t k) { return static_cast<std::int16_t>(48 + k % 24); };
    std::uint32_t queued = 0;
    bool accepted = true;
    // Under the guard: the overflow is a realtime path no other test reaches.
    KEEL_CHECK_REALTIME_SAFE("pool overflow", [&]() noexcept {
        for (std::int32_t t = 0; t < kNotes + 3; ++t) {
            if (t >= 3) {
                accepted = pool.handle(off(key(t - 3), 0, t - 3), t) && accepted;
                ++queued;
            }
            if (t < kNotes) {
                accepted = pool.handle(on(key(t), 0.8f, 0, t), t) && accepted;
                ++queued;
            }
        }
    });
    KEEL_REQUIRE(accepted);
    KEEL_CHECK_EQ(pool.pendingEvents(), Pool::kPendingEvents);
    const std::uint64_t early = pool.eventsLandedEarly();
    KEEL_CHECK_EQ(early, std::uint64_t{queued - Pool::kPendingEvents}); // one per event past the queue's size
    // Arrival order: every note on takes the next start sequence, so note k (id k) lands k + 1st
    // exactly when nothing overtook it. The voices the early landings started are reported by
    // the next tick, and every tick's starts are checked.
    std::uint32_t reported = 0;
    std::uint32_t outOfOrder = 0;
    std::uint32_t firstTickStarts = 0;
    for (std::int32_t t = 0; t < kNotes + 3; ++t) {
        const std::uint32_t started = pool.tick(t);
        firstTickStarts = t == 0 ? started : firstTickStarts;
        for (std::uint32_t i = 0; i < started; ++i) {
            const mod::VoiceSlot& slot = pool.slot(pool.startedVoice(i));
            outOfOrder += slot.sequence == static_cast<std::uint64_t>(slot.note.id) + 1 ? 0u : 1u;
            ++reported;
        }
    }
    const std::uint32_t held = pool.allocator().heldCount();
    std::printf("pool overflow: %u events queued before the first tick into a queue of %u: %llu landed early, "
                "%u starts reported (%u at the first tick), %u out of arrival order, %u voices held after the last tick\n",
                queued, Pool::kPendingEvents, static_cast<unsigned long long>(early), reported, firstTickStarts, outOfOrder, held);
    KEEL_CHECK_EQ(pool.pendingEvents(), 0u);
    KEEL_CHECK_EQ(pool.eventsLandedEarly(), early); // the ticks landed the rest on time
    KEEL_CHECK_EQ(outOfOrder, 0u);
    KEEL_CHECK_EQ(held, 0u);
    KEEL_CHECK_EQ(firstTickStarts, config.capacity); // every voice the early landings took, none due at tick 0 itself
    KEEL_CHECK_EQ(pool.notesStarted(), std::uint64_t{kNotes});
}

KEEL_TEST(pool_drives_the_modulation_runtime) {
    const base::NonRealtime nrt;
    mod::Matrix matrix;
    const std::uint32_t env = matrix.addSource(mod::SourceSpec::envelope("Env", 0.01f, 0.05f, 0.5f, 0.01f)).value();
    const std::uint32_t vel = matrix.addSource(mod::SourceSpec::note("Vel", mod::NoteValue::Velocity)).value();
    KEEL_REQUIRE(matrix.addConnection(mod::Connection{env, 0, 0.5f}).ok());
    KEEL_REQUIRE(matrix.addConnection(mod::Connection{vel, 0, 0.5f}).ok());
    mod::Runtime runtime(nrt, mod::RuntimeConfig{48000.0, 32, 4, 1, 1});
    auto plan = matrix.compile(nrt, table(), mod::PlanConfig{48000.0, 32});
    KEEL_REQUIRE(plan.ok());
    static_cast<void>(runtime.publish(std::move(plan.value())));
    runtime.beginBlock();
    Pool pool;
    Pool::Config config;
    config.capacity = 4;
    pool.configure(nrt, config);
    pool.attach(&runtime);
    KEEL_CHECK(pool.handle(on(60, 1.0f), 0));
    KEEL_CHECK_EQ(pool.tick(0), 1u);
    params::ModulationInput input(nrt, 1);
    runtime.tick(params::Tick{0, 0, 0}, input, pool.slots());
    KEEL_CHECK(runtime.voiceEnvelopeActive(env, 0)); // gated by the pool
    KEEL_CHECK_NEAR(runtime.voiceModulation(0, 0), 0.5f * (1.0f / 15.0f) + 0.5f, 1e-4f);
    KEEL_CHECK_EQ(runtime.voiceModulation(0, 1), 0.0f);
    KEEL_CHECK(pool.handle(off(60), 1));
    for (int t = 1; t < 400; ++t) {
        static_cast<void>(pool.tick(t));
        runtime.tick(params::Tick{t, 32 * t, 0}, input, pool.slots());
        if (!runtime.voiceEnvelopeActive(env, 0)) {
            pool.finished(0); // the product frees the voice when its envelope ends
            break;
        }
    }
    KEEL_CHECK_FALSE(pool.active(0));
    KEEL_CHECK_FALSE(runtime.voiceEnvelopeActive(env, 0));
    // A stolen voice ends its note for the runtime before the new one starts.
    for (int i = 0; i < 5; ++i) {
        KEEL_CHECK(pool.handle(on(static_cast<std::int16_t>(60 + i)), 500));
    }
    KEEL_CHECK_EQ(pool.tick(500), 4u); // four voices, one of them twice
    KEEL_CHECK_EQ(pool.steals(), std::uint64_t{1});
    runtime.tick(params::Tick{500, 16000, 0}, input, pool.slots());
    KEEL_CHECK_EQ(pool.activeCount(), 4u);
    runtime.endBlock();
    KEEL_CHECK_REALTIME_SAFE("pool handle", [&]() noexcept {
        static_cast<void>(pool.handle(on(72), 600));
        static_cast<void>(pool.handle(off(72), 601));
        static_cast<void>(pool.tick(600));
        static_cast<void>(pool.tick(601));
    });
}
