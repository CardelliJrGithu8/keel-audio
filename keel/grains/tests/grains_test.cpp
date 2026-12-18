// The grain engine: the pool's slot lifetime, the scheduler's absolute-phase timing, derived
// randomness and steal policies, the renderer's exact grain lengths, windows, pans, directions
// and bounds, the engine's independence of the block plan and the worker count, and what follows
// a job given up while a participant is still inside it.

#include <keel/audio/buffer.hpp>
#include <keel/base/clock.hpp>
#include <keel/dsp/window.hpp>
#include <keel/dsp/sinc_table.hpp>
#include <keel/grains/engine.hpp>
#include <keel/grains/pool.hpp>
#include <keel/grains/renderer.hpp>
#include <keel/grains/scheduler.hpp>
#include <keel/grains/source.hpp>
#include <keel/rt/realtime.hpp>
#include <keel/rt/scope.hpp>
#include <keel/rt/testing/controlled_worker.hpp>
#include <keel/rt/wake.hpp>
#include <keel/rt/worker_pool.hpp>
#include <keel/simd/dispatch.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <numbers>
#include <span>
#include <thread>
#include <vector>

using namespace keel;
using keel::base::Frames;
using keel::base::NonRealtime;
using keel::base::SamplePosition;

namespace {

constexpr double kRate = 48000.0;
constexpr Frames kPeriod = 32;

/// A deadline no scheduler delay reaches, for a test whose subject is results rather than timing:
/// the audio thread's budget and the workers' barrier both get it, since either one passing
/// abandons a block (docs/TESTING.md, executor suites under load).
constexpr std::uint64_t kNoSchedulerDelayReaches = 60'000'000'000;

/// A mono sample holding a sine (or a ramp) at 48 kHz.
grains::Sample makeSample(const NonRealtime& nrt, std::int64_t frames, bool ramp) {
    grains::Sample sample;
    const bool configured = sample.configure(nrt, 1, frames, kRate).ok(); // evaluated outside the assert
    KEEL_ASSERT(configured);
    static_cast<void>(configured);
    std::span<float> data = sample.channel(0);
    for (std::int64_t i = 0; i < frames; ++i) {
        data[static_cast<std::size_t>(i)] = ramp ? static_cast<float>(i)
                                                 : 0.5f * static_cast<float>(std::sin(2.0 * std::numbers::pi * 441.0 * static_cast<double>(i) / kRate));
    }
    return sample;
}

/// Ticks a scheduler over [0, frames) in segments of `segmentLength` that never cross a control
/// period; returns every birth frame in order.
std::vector<SamplePosition> runScheduler(grains::Scheduler& scheduler, grains::GrainPool& pool, const grains::SourceViews& sources,
                                         const grains::Controls& controls, SamplePosition frames, Frames segmentLength,
                                         std::vector<std::int32_t>* slots = nullptr) {
    std::vector<SamplePosition> births;
    SamplePosition at = 0;
    while (at < frames) {
        const std::int64_t tick = at / kPeriod;
        const SamplePosition cellEnd = (tick + 1) * kPeriod;
        const Frames length = static_cast<Frames>(std::min<SamplePosition>({cellEnd - at, frames - at, segmentLength}));
        static_cast<void>(scheduler.harvest(pool, at));
        scheduler.tick(grains::Segment{at, length, tick}, controls, sources, pool);
        for (const grains::Scheduler::Birth& birth : scheduler.lastBirths()) {
            births.push_back(birth.frame);
            if (slots != nullptr) {
                slots->push_back(birth.slot);
            }
        }
        at += length;
    }
    return births;
}

struct SchedulerRig {
    NonRealtime nrt;
    grains::Config config;
    grains::GrainPool pool;
    grains::Scheduler scheduler;
    grains::SourceViews sources;
    grains::Sample sample;
    grains::Controls controls;

    explicit SchedulerRig(std::uint32_t maxGrains = 64) : sample(makeSample(nrt, 48000, false)) {
        config.maxGrains = maxGrains;
        config.maxStreams = 2;
        config.maxSources = 2;
        const bool ready = pool.allocate(nrt, maxGrains).ok() && scheduler.prepare(nrt, config, kRate, kPeriod).ok() &&
                           sources.configure(nrt, 2).ok(); // evaluated outside the assert
        KEEL_ASSERT(ready);
        static_cast<void>(ready);
        sources.set(0, sample.view(kRate));
        controls.maxActiveGrains = maxGrains;
    }
};

/// Renders `frames` of an engine in blocks of the given sizes (cycling), stereo, and returns the
/// two channels; with a context, as a realtime thread with `workers` and a budget no scheduler
/// delay reaches.
std::vector<std::vector<float>> runEngine(const NonRealtime& nrt, grains::GrainEngine& engine, const grains::Sample& sample,
                                          const grains::StreamControls& stream, const std::vector<Frames>& blocks, Frames frames,
                                          rt::WorkerSource* workers = nullptr, rt::RealtimeThreadContext* context = nullptr) {
    audio::Buffer<float> buffer(nrt, 2, frames);
    engine.reset();
    engine.setSeed(7);
    engine.sources().set(0, sample.view(kRate));
    engine.setStreamControls(0, stream);
    Frames position = 0;
    std::size_t cycle = 0;
    while (position < frames) {
        const Frames count = std::min(blocks[cycle % blocks.size()], frames - position);
        audio::View<float> view = buffer.view().slice(position, count);
        if (context != nullptr) {
            rt::RealtimeScope scope(*context);
            engine.process(view, static_cast<SamplePosition>(position), workers, &scope.token(),
                           kNoSchedulerDelayReaches);
        } else {
            engine.process(view, static_cast<SamplePosition>(position));
        }
        position += count;
        ++cycle;
    }
    std::vector<std::vector<float>> out(2, std::vector<float>(frames));
    for (std::uint32_t c = 0; c < 2; ++c) {
        const std::span<const float> channel = buffer.view().channel(c);
        for (Frames f = 0; f < frames; ++f) {
            out[c][f] = channel[f];
        }
    }
    return out;
}

std::size_t differences(const std::vector<float>& a, const std::vector<float>& b) {
    std::size_t n = 0;
    for (std::size_t i = 0; i < a.size() && i < b.size(); ++i) {
        n += a[i] != b[i] ? 1u : 0u;
    }
    return n + (a.size() > b.size() ? a.size() - b.size() : b.size() - a.size());
}

float peakOf(const std::vector<float>& a) {
    float peak = 0.0f;
    for (const float v : a) {
        peak = std::fmax(peak, std::fabs(v));
    }
    return peak;
}

grains::StreamControls cloudControls() {
    grains::StreamControls s;
    s.active = true;
    s.trigger = grains::TriggerMode::Density;
    s.density = 300.0f;
    s.triggerJitter = 0.5f;
    s.positionMode = grains::PositionMode::RandomInRegion;
    s.sizeSeconds = 0.03f;
    s.sizeRandom = 0.5f;
    s.pitchRandomSemitones = 4.0f;
    s.reverseProbability = 0.3f;
    s.panRandom = 1.0f;
    s.gainRandomDb = 6.0f;
    s.windowShapeRandom = 0.5f;
    s.pitchGlideSemitones = 2.0f;
    s.panDrift = 0.2f;
    return s;
}

} // namespace

KEEL_TEST(grains_pool_spawns_kills_and_harvests_by_death_frame) {
    const NonRealtime nrt;
    grains::GrainPool pool;
    KEEL_REQUIRE(pool.allocate(nrt, 4).ok());
    grains::GrainParams params;
    params.lengthFrames = 10.0f;
    params.deathFrame = 10;
    const std::int32_t a = pool.spawn(params);
    params.deathFrame = 20;
    const std::int32_t b = pool.spawn(params);
    params.deathFrame = 30;
    const std::int32_t c = pool.spawn(params);
    KEEL_CHECK_EQ(a, 0);
    KEEL_CHECK_EQ(b, 1);
    KEEL_CHECK_EQ(c, 2);
    KEEL_CHECK_EQ(pool.activeCount(), 3u);
    KEEL_CHECK(pool.sequence()[0] < pool.sequence()[1] && pool.sequence()[1] < pool.sequence()[2]);
    KEEL_CHECK_EQ(pool.harvestBefore(20), 2u); // death frames 10 and 20 have arrived
    KEEL_CHECK_EQ(pool.activeCount(), 1u);
    KEEL_CHECK(!pool.isActive(a));
    KEEL_CHECK(pool.isActive(c));
    pool.kill(c);
    pool.kill(c); // idempotent
    KEEL_CHECK_EQ(pool.activeCount(), 0u);
    const std::uint64_t next = pool.nextSequence();
    pool.clear();
    KEEL_CHECK_EQ(pool.nextSequence(), next); // sequence numbers never repeat
    params.deathFrame = 5;
    for (int i = 0; i < 4; ++i) {
        KEEL_CHECK(pool.spawn(params) >= 0);
    }
    KEEL_CHECK_EQ(pool.spawn(params), -1); // full
    pool.flags()[1] |= grains::kGrainDead;
    KEEL_CHECK_EQ(pool.harvestDead(), 1u);
}

KEEL_TEST(grains_scheduler_rate_mode_births_land_on_the_absolute_grid_under_every_split) {
    SchedulerRig rig;
    grains::StreamControls s;
    s.active = true;
    s.trigger = grains::TriggerMode::Rate;
    s.rateHz = 100.0f; // every 480 frames
    s.sizeSeconds = 0.005f;
    rig.scheduler.setStreamControls(0, s);
    std::vector<std::int32_t> slots;
    const std::vector<SamplePosition> births = runScheduler(rig.scheduler, rig.pool, rig.sources, rig.controls, 4800, 32, &slots);
    KEEL_REQUIRE_EQ(births.size(), std::size_t{10});
    for (std::size_t i = 0; i < births.size(); ++i) {
        KEEL_CHECK_EQ(births[i], static_cast<SamplePosition>(480 * i));
        KEEL_CHECK(slots[i] >= 0);
    }
    // The same run cut into 7-frame segments: the same births in the same slots.
    SchedulerRig split;
    split.scheduler.setStreamControls(0, s);
    std::vector<std::int32_t> splitSlots;
    const std::vector<SamplePosition> splitBirths = runScheduler(split.scheduler, split.pool, split.sources, split.controls, 4800, 7, &splitSlots);
    KEEL_CHECK(splitBirths == births);
    KEEL_CHECK(splitSlots == slots);
    KEEL_CHECK_EQ(rig.scheduler.streamBirthIndex(0), std::uint64_t{10});
}

KEEL_TEST(grains_scheduler_derived_randomness_is_reproducible_and_purpose_stable) {
    grains::StreamControls s = cloudControls();
    s.density = 100.0f;
    s.reverseProbability = 0.0f; // a reversed grain starts at the far end of its span, which the pitch sets
    SchedulerRig a;
    a.scheduler.setSeed(42);
    a.scheduler.setStreamControls(0, s);
    const std::vector<SamplePosition> birthsA = runScheduler(a.scheduler, a.pool, a.sources, a.controls, 9600, 32);
    SchedulerRig b;
    b.scheduler.setSeed(42);
    b.scheduler.setStreamControls(0, s);
    const std::vector<SamplePosition> birthsB = runScheduler(b.scheduler, b.pool, b.sources, b.controls, 9600, 32);
    KEEL_REQUIRE(birthsA.size() > 10);
    KEEL_CHECK(birthsA == birthsB); // same seed: same jittered frames
    for (std::uint32_t i = 0; i < a.pool.capacity(); ++i) {
        KEEL_CHECK_EQ(a.pool.position()[i], b.pool.position()[i]);
        KEEL_CHECK_EQ(a.pool.increment()[i], b.pool.increment()[i]);
    }
    // Another seed moves the births; a different pitch randomisation does not (the purpose axis).
    SchedulerRig c;
    c.scheduler.setSeed(43);
    c.scheduler.setStreamControls(0, s);
    KEEL_CHECK(runScheduler(c.scheduler, c.pool, c.sources, c.controls, 9600, 32) != birthsA);
    SchedulerRig d;
    d.scheduler.setSeed(42);
    grains::StreamControls pitchier = s;
    pitchier.pitchRandomSemitones = 12.0f;
    d.scheduler.setStreamControls(0, pitchier);
    KEEL_CHECK(runScheduler(d.scheduler, d.pool, d.sources, d.controls, 9600, 32) == birthsA);
    bool incrementDiffers = false;
    for (std::uint32_t i = 0; i < a.pool.capacity(); ++i) {
        KEEL_CHECK_EQ(a.pool.position()[i], d.pool.position()[i]); // positions untouched
        incrementDiffers = incrementDiffers || a.pool.increment()[i] != d.pool.increment()[i];
    }
    KEEL_CHECK(incrementDiffers);
}

KEEL_TEST(grains_scheduler_gate_on_arms_the_schedule_at_the_event_frame) {
    SchedulerRig rig;
    grains::StreamControls s;
    s.active = true;
    s.trigger = grains::TriggerMode::Rate;
    s.rateHz = 1000.0f; // every 48 frames
    s.sizeSeconds = 0.001f;
    rig.scheduler.setStreamControls(0, s);
    rig.scheduler.triggerStreamGate(0, false, 0);
    static_cast<void>(rig.scheduler.harvest(rig.pool, 0));
    rig.scheduler.tick(grains::Segment{0, 32, 0}, rig.controls, rig.sources, rig.pool);
    KEEL_CHECK_EQ(rig.scheduler.lastBirths().size(), std::size_t{0});
    rig.scheduler.triggerStreamGate(0, true, 10); // frame 42 of the stream
    static_cast<void>(rig.scheduler.harvest(rig.pool, 32));
    rig.scheduler.tick(grains::Segment{32, 32, 1}, rig.controls, rig.sources, rig.pool);
    KEEL_REQUIRE_EQ(rig.scheduler.lastBirths().size(), std::size_t{1});
    KEEL_CHECK_EQ(rig.scheduler.lastBirths()[0].frame, SamplePosition{42});
    KEEL_CHECK_EQ(rig.scheduler.lastBirths()[0].offset, Frames{10});
    KEEL_CHECK_EQ(rig.scheduler.streamScanOrigin(0), SamplePosition{42});
    // An external trigger while the gate is open adds a birth at its own frame.
    rig.scheduler.triggerGrain(0, 5);
    static_cast<void>(rig.scheduler.harvest(rig.pool, 64));
    rig.scheduler.tick(grains::Segment{64, 32, 2}, rig.controls, rig.sources, rig.pool);
    KEEL_REQUIRE_EQ(rig.scheduler.lastBirths().size(), std::size_t{2});
    KEEL_CHECK_EQ(rig.scheduler.lastBirths()[0].frame, SamplePosition{69});
    KEEL_CHECK_EQ(rig.scheduler.lastBirths()[1].frame, SamplePosition{90}); // 42 + 48
}

KEEL_TEST(grains_scheduler_steal_policies_are_deterministic) {
    for (const grains::StealPolicy policy : {grains::StealPolicy::Oldest, grains::StealPolicy::Newest, grains::StealPolicy::Quietest,
                                             grains::StealPolicy::RefuseNew}) {
        SchedulerRig rig(4);
        rig.controls.steal = policy;
        rig.controls.maxActiveGrains = 4;
        grains::StreamControls s;
        s.active = true;
        s.trigger = grains::TriggerMode::Rate;
        s.rateHz = 6000.0f; // every 8 frames: 6 births in 48 frames
        s.sizeSeconds = 0.1f;   // long: nothing dies on its own
        rig.scheduler.setStreamControls(0, s);
        static_cast<void>(runScheduler(rig.scheduler, rig.pool, rig.sources, rig.controls, 48, 32));
        KEEL_CHECK_EQ(rig.pool.activeCount(), 4u);
        std::vector<std::uint64_t> alive;
        for (std::uint32_t i = 0; i < 4; ++i) {
            if (rig.pool.isActive(static_cast<std::int32_t>(i))) {
                alive.push_back(rig.pool.sequence()[i]);
            }
        }
        std::sort(alive.begin(), alive.end());
        if (policy == grains::StealPolicy::Oldest) {
            KEEL_CHECK((alive == std::vector<std::uint64_t>{2, 3, 4, 5}));
            KEEL_CHECK_EQ(rig.scheduler.stolenThisTick(), 2u);
        } else if (policy == grains::StealPolicy::Newest) {
            KEEL_CHECK((alive == std::vector<std::uint64_t>{0, 1, 2, 5}));
        } else if (policy == grains::StealPolicy::Quietest) {
            // Every grain has the same window estimate near its start; the oldest is the quietest
            // by tie-break at equal levels only when levels tie, otherwise the one nearest its end.
            KEEL_CHECK_EQ(alive.size(), std::size_t{4});
        } else {
            KEEL_CHECK((alive == std::vector<std::uint64_t>{0, 1, 2, 3}));
            KEEL_CHECK_EQ(rig.scheduler.refusedThisTick(), 2u);
        }
    }
}

KEEL_TEST(grains_renderer_renders_a_grain_exactly_its_length_with_window_and_pan) {
    const NonRealtime nrt;
    grains::Config config;
    config.maxGrains = 8;
    config.grainsPerPartition = 4;
    grains::GrainPool pool;
    KEEL_REQUIRE(pool.allocate(nrt, 8).ok());
    grains::Renderer renderer;
    KEEL_REQUIRE(renderer.prepare(nrt, config, 64).ok());
    KEEL_CHECK_EQ(renderer.partitionCount(), 2u);
    dsp::WindowBank windows;
    grains::Sample sample;
    KEEL_REQUIRE(sample.configure(nrt, 1, 1000, kRate).ok());
    for (float& v : sample.channel(0)) {
        v = 1.0f; // DC: the output is the envelope
    }
    grains::SourceViews sources;
    KEEL_REQUIRE(sources.configure(nrt, 1).ok());
    sources.set(0, sample.view(kRate));
    grains::GrainParams params;
    params.position = 100.0;
    params.increment = 1.0;
    params.incrementEnd = 1.0;
    params.lengthFrames = 100.0f;
    params.panStart = -1.0f;
    params.panEnd = -1.0f;
    params.windowIndex = dsp::WindowBank::index(dsp::WindowType::Hann, 0.5f);
    params.sourceVersion = sample.version();
    params.deathFrame = 100;
    KEEL_REQUIRE_EQ(pool.spawn(params), 0);
    audio::Buffer<float> out(nrt, 2, 64);
    renderer.render(pool, sources, windows, out.view(), 64);
    const dsp::WindowTable& hann = windows.table(params.windowIndex);
    for (Frames f = 0; f < 64; ++f) {
        KEEL_CHECK_NEAR(out.view().channel(0)[f], hann.at(static_cast<float>(f) / 100.0f), 1e-6f);
        KEEL_CHECK_EQ(out.view().channel(1)[f], 0.0f); // hard left is exact silence on the right
    }
    KEEL_CHECK(!(pool.flags()[0] & grains::kGrainDead));
    renderer.render(pool, sources, windows, out.view(), 64);
    KEEL_CHECK(pool.flags()[0] & grains::kGrainDead); // 36 frames left, rendered, then dead
    KEEL_CHECK(out.view().channel(0)[35] > 0.0f);
    KEEL_CHECK_EQ(out.view().channel(0)[36], 0.0f);
    KEEL_CHECK_NEAR(pool.age()[0], 100.0f, 1e-5f);
    // A centre pan is -3 dB on both sides; hard right is exact.
    float l = 0.0f;
    float r = 0.0f;
    renderer.panGains(0.0f, l, r);
    KEEL_CHECK_NEAR(l, std::numbers::sqrt2_v<float> * 0.5f, 1e-3f);
    KEEL_CHECK_NEAR(r, l, 1e-6f);
    renderer.panGains(1.0f, l, r);
    KEEL_CHECK_EQ(l, 0.0f);
    KEEL_CHECK_EQ(r, 1.0f);
}

KEEL_TEST(grains_renderer_starts_a_grain_at_its_birth_frame_in_both_paths) {
    // A grain born ten frames into the segment is silent and does not age before its frame, then
    // renders exactly its length from there; a grain born past the segment renders nothing and
    // keeps its state until its frame comes. The scalar loop and the batches agree.
    const NonRealtime nrt;
    dsp::WindowBank windows;
    grains::Sample sample;
    KEEL_REQUIRE(sample.configure(nrt, 1, 1000, kRate).ok());
    for (float& v : sample.channel(0)) {
        v = 1.0f; // DC: the output is the envelope
    }
    grains::SourceViews sources;
    KEEL_REQUIRE(sources.configure(nrt, 1).ok());
    sources.set(0, sample.view(kRate));
    const std::uint16_t hannIndex = dsp::WindowBank::index(dsp::WindowType::Hann, 0.5f);
    const dsp::WindowTable& hann = windows.table(hannIndex);
    for (const bool batch : {false, true}) {
        grains::Config config;
        config.maxGrains = 8;
        config.grainsPerPartition = 4;
        config.interpolation = grains::Interpolation::Linear;
        config.batchGrains = batch;
        grains::GrainPool pool;
        KEEL_REQUIRE(pool.allocate(nrt, 8).ok());
        grains::Renderer renderer;
        KEEL_REQUIRE(renderer.prepare(nrt, config, 64).ok());
        KEEL_CHECK_EQ(renderer.batching(), batch);
        grains::GrainParams params;
        params.position = 100.0;
        params.increment = 1.0;
        params.incrementEnd = 1.0;
        params.lengthFrames = 100.0f;
        params.panStart = -1.0f;
        params.panEnd = -1.0f;
        params.windowIndex = hannIndex;
        params.sourceVersion = sample.version();
        params.birthFrame = 1010;
        params.deathFrame = 1110;
        KEEL_REQUIRE_EQ(pool.spawn(params), 0);
        params.birthFrame = 1064; // the first frame of the next segment
        params.deathFrame = 1164;
        KEEL_REQUIRE_EQ(pool.spawn(params), 1);
        audio::Buffer<float> out(nrt, 2, 64);
        renderer.render(pool, sources, windows, out.view(), 64, 1000);
        for (Frames f = 0; f < 64; ++f) {
            const float expected = f < 10 ? 0.0f : hann.at(static_cast<float>(f - 10) / 100.0f);
            KEEL_CHECK_NEAR(out.view().channel(0)[f], expected, 1e-5f);
            KEEL_CHECK_EQ(out.view().channel(1)[f], 0.0f);
        }
        KEEL_CHECK_NEAR(pool.age()[0], 54.0f, 1e-6f);
        KEEL_CHECK_EQ(pool.age()[1], 0.0f);
        KEEL_CHECK_EQ(pool.position()[1], 100.0);
        KEEL_CHECK(!(pool.flags()[1] & grains::kGrainDead));
        // Next segment: grain 0 has 46 frames left, grain 1 starts on frame 0.
        renderer.render(pool, sources, windows, out.view(), 64, 1064);
        KEEL_CHECK(pool.flags()[0] & grains::kGrainDead);
        KEEL_CHECK_NEAR(pool.age()[0], 100.0f, 1e-5f);
        KEEL_CHECK_NEAR(pool.age()[1], 64.0f, 1e-6f);
        KEEL_CHECK(out.view().channel(0)[45] > hann.at(45.0f / 100.0f)); // grain 0's last frame still adds
        for (Frames f = 46; f < 64; ++f) {
            KEEL_CHECK_NEAR(out.view().channel(0)[f], hann.at(static_cast<float>(f) / 100.0f), 1e-5f);
        }
        KEEL_CHECK_EQ(renderer.batchesRendered() > 0u, batch);
    }
}

KEEL_TEST(grains_renderer_reverse_grains_read_backwards_and_bounds_are_silent) {
    const NonRealtime nrt;
    grains::Config config;
    config.maxGrains = 4;
    config.interpolation = grains::Interpolation::Linear;
    config.outputChannels = 1;
    grains::GrainPool pool;
    KEEL_REQUIRE(pool.allocate(nrt, 4).ok());
    grains::Renderer renderer;
    KEEL_REQUIRE(renderer.prepare(nrt, config, 32).ok());
    dsp::WindowBank windows;
    grains::Sample sample = makeSample(nrt, 1000, true); // ramp: value == frame index
    grains::SourceViews sources;
    KEEL_REQUIRE(sources.configure(nrt, 1).ok());
    sources.set(0, sample.view(kRate));
    grains::GrainParams params;
    params.position = 500.0;
    params.increment = -1.0;
    params.incrementEnd = -1.0;
    params.lengthFrames = 32.0f;
    params.windowIndex = dsp::WindowBank::index(dsp::WindowType::Hann, 0.5f);
    params.sourceVersion = sample.version();
    params.flags = grains::kGrainReverse;
    KEEL_REQUIRE_EQ(pool.spawn(params), 0);
    audio::Buffer<float> out(nrt, 1, 32);
    renderer.render(pool, sources, windows, out.view(), 32);
    const std::span<const float> mono = out.view().channel(0);
    const dsp::WindowTable& hann = windows.table(params.windowIndex);
    for (Frames f = 0; f < 32; ++f) {
        // Integer positions read exactly with the linear policy: 500, 499, 498 ... under the window.
        KEEL_CHECK_NEAR(mono[f], static_cast<float>(500 - static_cast<int>(f)) * hann.at(static_cast<float>(f) / 32.0f), 1e-3f);
    }
    KEEL_CHECK(pool.flags()[0] & grains::kGrainDead);
    KEEL_CHECK_NEAR(pool.position()[0], 468.0, 1e-9);
    // A grain that runs off the end reads silence past the last frame (gated), and no memory
    // outside the sample: frames 995, 997, 999 then out of range.
    pool.clear();
    params.position = 995.0;
    params.increment = 2.0;
    params.incrementEnd = 2.0;
    params.flags = 0;
    KEEL_REQUIRE_EQ(pool.spawn(params), 0);
    renderer.render(pool, sources, windows, out.view(), 32);
    KEEL_CHECK_NEAR(mono[1], 997.0f * hann.at(1.0f / 32.0f), 1e-3f);
    for (Frames f = 3; f < 32; ++f) {
        KEEL_CHECK_EQ(mono[f], 0.0f);
    }
    KEEL_CHECK(pool.position()[0] > 1000.0);
    // NaN in the pool is sanitised.
    pool.position()[0] = std::numeric_limits<double>::quiet_NaN();
    pool.age()[0] = 0.0f;
    pool.flags()[0] = grains::kGrainActive;
    renderer.render(pool, sources, windows, out.view(), 32);
    for (Frames f = 0; f < 32; ++f) {
        KEEL_CHECK(std::isfinite(mono[f]));
    }
}

KEEL_TEST(grains_kernels_sparse_edition_is_bit_identical_to_the_lanes) {
    // The renderer picks the sparse edition of a batch kernel by how many lanes are live, and
    // that count can change with where the host cuts the block, so the two editions must
    // produce the same bits: output, positions and ages. Every policy (Linear, Hermite, the two
    // sincs from their tables), one, three and four live lanes (a stereo sample lane, a ring lane, a
    // lane at the source's end, a ring lane past 2^31 frames), on every target.
    const NonRealtime nrt;
    std::uint32_t seed = 4242u;
    const auto noise = [&seed]() {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<float>(static_cast<std::int32_t>(seed >> 8) - (1 << 23)) / static_cast<float>(1 << 23);
    };
    grains::Sample sample;
    KEEL_REQUIRE(sample.configure(nrt, 2, 4000, kRate).ok());
    for (std::uint32_t c = 0; c < 2; ++c) {
        for (float& v : sample.channel(c)) {
            v = noise();
        }
    }
    grains::LiveRing ring;
    KEEL_REQUIRE(ring.configure(nrt, 1, 2048).ok());
    {
        std::vector<float> block(2048);
        for (float& v : block) {
            v = noise();
        }
        const float* in[1] = {block.data()};
        ring.write(in, 2048);
    }
    const grains::SourceView sampleView = sample.view(kRate);
    const grains::SourceView ringView = ring.view();
    dsp::WindowBank windows;
    std::array<float, 2 * (grains::Renderer::kPanTableSteps + 2)> panTable{};
    for (std::size_t i = 0; i < panTable.size(); ++i) {
        panTable[i] = 0.5f + 0.5f * std::sin(0.37f * static_cast<float>(i));
    }
    alignas(64) static constexpr float kZeros[32] = {};
    constexpr int kLanes = grains::detail::GrainBatch::kLanes;
    const dsp::SincTable table8(nrt, 8);
    const dsp::SincTable table16(nrt, 16);
    const auto silent = [&](grains::detail::GrainBatch& b, int i) {
        b.position[i] = 8.0; // deep enough for sixteen taps on either side
        b.increment[i] = 0.0;
        b.incrementSpan[i] = 0.0;
        b.gateLow[i] = 8.0;
        b.gateHigh[i] = 9.0;
        b.age[i] = 0.0f;
        b.phaseInc[i] = 0.0f;
        b.ampBase[i] = 0.0f;
        b.ampSpan[i] = 0.0f;
        b.panBase[i] = -1.0f;
        b.panSpan[i] = 0.0f;
        b.fadeStep[i] = 0.0f;
        b.start[i] = 0.0f;
        b.end[i] = 0.0f;
        b.mask[i] = -1;
        b.left[i] = kZeros;
        b.right[i] = kZeros;
        b.windowTable[i] = kZeros;
    };
    for (const simd::Target target : {simd::Target::Baseline, simd::Target::Avx2}) {
        if (!simd::isTargetCompiled(target) || !simd::isTargetSupported(target)) {
            continue;
        }
        const grains::detail::GrainKernels& kernels = grains::detail::grainKernels(target);
        const grains::detail::RenderBatchFn laneEditions[4] = {kernels.linear, kernels.hermite, kernels.sinc8, kernels.sinc16};
        const grains::detail::RenderBatchFn sparseEditions[4] = {kernels.linearSparse, kernels.hermiteSparse, kernels.sinc8Sparse,
                                                                  kernels.sinc16Sparse};
        for (int policy = 0; policy < 4; ++policy) {
            for (const int liveLanes : {1, 3, 4}) {
                grains::detail::GrainBatch batch;
                for (int i = 0; i < kLanes; ++i) {
                    silent(batch, i);
                }
                const dsp::SincTable* table = policy == 2 ? &table8 : (policy == 3 ? &table16 : nullptr);
                batch.sincRows = table != nullptr ? table->row(0) : nullptr;
                batch.sincOversample = table != nullptr ? table->oversample() : 0;
                // Lane 1: a stereo sample lane with a glide, a fade and a late start.
                batch.position[1] = 100.25;
                batch.increment[1] = 1.5;
                batch.incrementSpan[1] = -0.001;
                batch.gateLow[1] = 0.0;
                batch.gateHigh[1] = static_cast<double>(sampleView.length - 1);
                batch.age[1] = 10.0f;
                batch.phaseInc[1] = 1.0f / 300.0f;
                batch.ampBase[1] = 0.8f;
                batch.ampSpan[1] = -0.3f;
                batch.panBase[1] = -0.4f;
                batch.panSpan[1] = 0.5f;
                batch.fadeStep[1] = 1.0f / 63.0f;
                batch.start[1] = 3.0f;
                batch.end[1] = 64.0f;
                batch.mask[1] = -1;
                batch.left[1] = sampleView.channels[0];
                batch.right[1] = sampleView.channels[1];
                batch.windowTable[1] = windows.table(dsp::WindowBank::index(dsp::WindowType::Hann, 0.5f)).data();
                if (liveLanes == 4) {
                    // Lane 3: a ring lane whose position has passed 2^31, as a live ring's does in hours.
                    batch.position[3] = 6442450944.0 + 700.25;
                    batch.increment[3] = 1.02;
                    batch.incrementSpan[3] = -0.001;
                    batch.gateLow[3] = -2.0e12;
                    batch.gateHigh[3] = 2.0e12;
                    batch.age[3] = 20.0f;
                    batch.phaseInc[3] = 1.0f / 200.0f;
                    batch.ampBase[3] = 0.7f;
                    batch.ampSpan[3] = 0.1f;
                    batch.panBase[3] = 0.3f;
                    batch.panSpan[3] = 0.0f;
                    batch.fadeStep[3] = 0.0f;
                    batch.start[3] = 0.0f;
                    batch.end[3] = 64.0f;
                    batch.mask[3] = static_cast<std::int32_t>(ringView.mask);
                    batch.left[3] = ringView.channels[0];
                    batch.right[3] = ringView.channels[0];
                    batch.windowTable[3] = windows.table(1).data();
                }
                if (liveLanes >= 3) {
                    // Lane 5: a reversed ring lane. Lane 6: a mono lane running off the source's end.
                    batch.position[5] = 1500.7;
                    batch.increment[5] = -0.98;
                    batch.incrementSpan[5] = 0.002;
                    batch.gateLow[5] = -2.0e12;
                    batch.gateHigh[5] = 2.0e12;
                    batch.age[5] = 200.0f;
                    batch.phaseInc[5] = 1.0f / 400.0f;
                    batch.ampBase[5] = 1.0f;
                    batch.ampSpan[5] = 0.0f;
                    batch.panBase[5] = 0.9f;
                    batch.panSpan[5] = -0.2f;
                    batch.fadeStep[5] = 0.0f;
                    batch.start[5] = 0.0f;
                    batch.end[5] = 40.0f;
                    batch.mask[5] = static_cast<std::int32_t>(ringView.mask);
                    batch.left[5] = ringView.channels[0];
                    batch.right[5] = ringView.channels[0];
                    batch.windowTable[5] = windows.table(1).data();
                    batch.position[6] = 3990.9;
                    batch.increment[6] = 2.0;
                    batch.incrementSpan[6] = 0.0;
                    batch.gateLow[6] = 0.0;
                    batch.gateHigh[6] = static_cast<double>(sampleView.length - 1);
                    batch.age[6] = 0.0f;
                    batch.phaseInc[6] = 1.0f / 64.0f;
                    batch.ampBase[6] = 0.5f;
                    batch.ampSpan[6] = 0.5f;
                    batch.panBase[6] = 0.0f;
                    batch.panSpan[6] = 0.0f;
                    batch.fadeStep[6] = 0.0f;
                    batch.start[6] = 10.0f;
                    batch.end[6] = 64.0f;
                    batch.mask[6] = -1;
                    batch.left[6] = sampleView.channels[0];
                    batch.right[6] = sampleView.channels[0];
                    batch.windowTable[6] = windows.table(2).data();
                }
                batch.anyStereo = 1;
                grains::detail::GrainBatch lanesBatch = batch;
                grains::detail::GrainBatch sparseBatch = batch;
                alignas(32) float accLanes[2][64];
                alignas(32) float accSparse[2][64];
                for (int f = 0; f < 64; ++f) {
                    accLanes[0][f] = accSparse[0][f] = 0.01f * static_cast<float>(f);
                    accLanes[1][f] = accSparse[1][f] = -0.02f * static_cast<float>(f);
                }
                laneEditions[policy](lanesBatch, panTable.data(), accLanes[0], accLanes[1], 64);
                sparseEditions[policy](sparseBatch, panTable.data(), accSparse[0], accSparse[1], 64);
                KEEL_CHECK_EQ(std::memcmp(accLanes, accSparse, sizeof(accLanes)), 0);
                KEEL_CHECK_EQ(std::memcmp(lanesBatch.position, sparseBatch.position, sizeof(lanesBatch.position)), 0);
                KEEL_CHECK_EQ(std::memcmp(lanesBatch.age, sparseBatch.age, sizeof(lanesBatch.age)), 0);
                std::size_t sounding = 0;
                for (int f = 0; f < 64; ++f) {
                    sounding += accLanes[0][f] != 0.01f * static_cast<float>(f) ? 1 : 0;
                }
                KEEL_CHECK(sounding > 30u); // the lanes did render something
                KEEL_CHECK(lanesBatch.age[1] > 10.0f);
            }
        }
    }
}

KEEL_TEST(grains_kernels_read_a_ring_by_its_position_modulo_the_ring) {
    // A ring grain's position is the frames written so far less its delay: it grows for as long as
    // the ring is written, and passes 2^31 after 12 h 26 min at 48 kHz (3 h 6 min at 192 kHz). The
    // batched kernels made the index an int32 by a conversion that saturates, so from then on every
    // ring grain read the ring's first frames whatever its position was - in the default path, while
    // the scalar path stayed right (found by reading, by two readers, 2026-11-12). Here the same lane
    // is rendered at a position and at that position plus a whole number of rings that carries it
    // past 2^31, 2^32 and 2^33; the increment is an exact binary fraction, so the fractions are the
    // same and so must every output bit be. Both editions, every policy, every target.
    const NonRealtime nrt;
    std::uint32_t seed = 9001u;
    const auto noise = [&seed]() {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<float>(static_cast<std::int32_t>(seed >> 8) - (1 << 23)) / static_cast<float>(1 << 23);
    };
    grains::LiveRing ring;
    KEEL_REQUIRE(ring.configure(nrt, 1, 2048).ok());
    {
        std::vector<float> block(2048);
        for (float& v : block) {
            v = noise();
        }
        const float* in[1] = {block.data()};
        ring.write(in, 2048);
    }
    const grains::SourceView ringView = ring.view();
    dsp::WindowBank windows;
    std::array<float, 2 * (grains::Renderer::kPanTableSteps + 2)> panTable{};
    for (std::size_t i = 0; i < panTable.size(); ++i) {
        panTable[i] = 0.5f + 0.5f * std::sin(0.37f * static_cast<float>(i));
    }
    alignas(64) static constexpr float kZeros[32] = {};
    constexpr int kLanes = grains::detail::GrainBatch::kLanes;
    const dsp::SincTable table8(nrt, 8);
    const dsp::SincTable table16(nrt, 16);
    const auto makeBatch = [&](double whole, double increment, const dsp::SincTable* table) {
        grains::detail::GrainBatch b;
        for (int i = 0; i < kLanes; ++i) {
            b.position[i] = 8.0;
            b.increment[i] = 0.0;
            b.incrementSpan[i] = 0.0;
            b.gateLow[i] = 8.0;
            b.gateHigh[i] = 9.0;
            b.age[i] = 0.0f;
            b.phaseInc[i] = 0.0f;
            b.ampBase[i] = 0.0f;
            b.ampSpan[i] = 0.0f;
            b.panBase[i] = -1.0f;
            b.panSpan[i] = 0.0f;
            b.fadeStep[i] = 0.0f;
            b.start[i] = 0.0f;
            b.end[i] = 0.0f;
            b.mask[i] = -1;
            b.left[i] = kZeros;
            b.right[i] = kZeros;
            b.windowTable[i] = kZeros;
        }
        b.sincRows = table != nullptr ? table->row(0) : nullptr;
        b.sincOversample = table != nullptr ? table->oversample() : 0;
        b.position[2] = whole + 2040.75; // seven frames short of the ring's seam, so of 2^31 too when whole rings carry it there
        b.increment[2] = increment;
        b.gateLow[2] = -2.0e12;
        b.gateHigh[2] = 2.0e12;
        b.age[2] = 5.0f;
        b.phaseInc[2] = 1.0f / 256.0f;
        b.ampBase[2] = 1.0f;
        b.panBase[2] = 0.25f;
        b.end[2] = 64.0f;
        b.mask[2] = static_cast<std::int32_t>(ringView.mask);
        b.left[2] = ringView.channels[0];
        b.right[2] = ringView.channels[0];
        b.windowTable[2] = windows.table(dsp::WindowBank::index(dsp::WindowType::Hann, 0.5f)).data();
        b.anyStereo = 0;
        return b;
    };
    std::size_t compared = 0;
    std::size_t different = 0;
    for (const simd::Target target : {simd::Target::Baseline, simd::Target::Avx2}) {
        if (!simd::isTargetCompiled(target) || !simd::isTargetSupported(target)) {
            continue;
        }
        const grains::detail::GrainKernels& kernels = grains::detail::grainKernels(target);
        const grains::detail::RenderBatchFn editions[8] = {kernels.linear,       kernels.hermite,       kernels.sinc8,       kernels.sinc16,
                                                            kernels.linearSparse, kernels.hermiteSparse, kernels.sinc8Sparse, kernels.sinc16Sparse};
        for (int edition = 0; edition < 8; ++edition) {
            const int policy = edition % 4;
            const dsp::SincTable* table = policy == 2 ? &table8 : (policy == 3 ? &table16 : nullptr);
            for (const double increment : {1.0, -0.5, 1.75}) {
                grains::detail::GrainBatch nearBatch = makeBatch(0.0, increment, table);
                alignas(32) float reference[2][64] = {};
                editions[edition](nearBatch, panTable.data(), reference[0], reference[1], 64);
                std::size_t sounding = 0;
                for (int f = 0; f < 64; ++f) {
                    sounding += reference[0][f] != 0.0f ? 1u : 0u;
                }
                KEEL_CHECK(sounding > 40u);
                // Whole rings (2048 frames) that carry the position just short of 2^31, past it, past 2^32 and 2^33.
                for (const double whole : {2147481600.0, 2147483648.0, 2147483648.0 + 4096.0, 4294967296.0, 6442450944.0, 8589934592.0 + 2048.0}) {
                    grains::detail::GrainBatch farBatch = makeBatch(whole, increment, table);
                    alignas(32) float out[2][64] = {};
                    editions[edition](farBatch, panTable.data(), out[0], out[1], 64);
                    ++compared;
                    const bool same = std::memcmp(out, reference, sizeof(out)) == 0 && farBatch.position[2] - whole == nearBatch.position[2];
                    if (!same && different < 4) {
                        std::printf("    %s, edition %d, increment %g, %.0f frames on: frame 3 is %g, and %g near the start\n", simd::targetName(target),
                                    edition, increment, whole, static_cast<double>(out[0][3]), static_cast<double>(reference[0][3]));
                    }
                    different += same ? 0u : 1u;
                }
            }
        }
    }
    KEEL_CHECK(compared > 0u);
    KEEL_CHECK_EQ(different, std::size_t{0});
    std::printf("  a ring lane at 2040.75 and whole rings on, across 2^31 and up to 2^33: %zu of %zu renders differ\n", different, compared);
}

KEEL_TEST(grains_renderer_batches_match_the_scalar_reference_on_every_target) {
    // Two hundred grains of every kind (both directions, glides, fades, partway through their
    // lives, out of range, NaN, both sources, every window; half of the ring's grains at positions
    // past 2^31, where the batches read the ring's first frames until 2026-11-12 and the scalar
    // loop did not) rendered by the scalar loop and by the
    // batches of every policy on each compiled target the machine runs: the outputs agree to
    // rounding and the positions, ages and flags written back are the same.
    const NonRealtime nrt;
    std::uint32_t seed = 12345u;
    const auto noise = [&seed]() {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<float>(static_cast<std::int32_t>(seed >> 8) - (1 << 23)) / static_cast<float>(1 << 23);
    };
    grains::Sample stereoSample;
    KEEL_REQUIRE(stereoSample.configure(nrt, 2, 4000, kRate).ok());
    for (float& v : stereoSample.channel(0)) {
        v = noise();
    }
    for (float& v : stereoSample.channel(1)) {
        v = noise();
    }
    grains::LiveRing ring;
    KEEL_REQUIRE(ring.configure(nrt, 1, 2048).ok());
    {
        std::vector<float> block(2048);
        for (float& v : block) {
            v = noise();
        }
        const float* in[1] = {block.data()};
        ring.write(in, 2048);
    }
    grains::SourceViews sources;
    KEEL_REQUIRE(sources.configure(nrt, 2).ok());
    sources.set(0, stereoSample.view(kRate));
    sources.set(1, ring.view());
    dsp::WindowBank windows;
    constexpr std::uint32_t kGrains = 200;
    const auto spawnAll = [&](grains::GrainPool& pool) {
        std::uint32_t s = 777u;
        const auto uniform = [&s]() {
            s = s * 1664525u + 1013904223u;
            return static_cast<double>(s >> 8) / static_cast<double>(1u << 24);
        };
        for (std::uint32_t i = 0; i < kGrains; ++i) {
            grains::GrainParams p;
            p.source = static_cast<std::uint8_t>(i % 3 == 0 ? 1 : 0);
            p.position = p.source == 1 ? uniform() * 4096.0 - 1024.0 : uniform() * 4300.0 - 100.0;
            if (i % 6 == 0) {
                p.position += 6442450944.0; // a ring grain (every third is one), 3 * 2^31 frames on
            }
            p.increment = uniform() * 6.0 - 3.0;
            p.incrementEnd = p.increment + (uniform() - 0.5) * 0.5;
            p.lengthFrames = static_cast<float>(1.0 + uniform() * 700.0);
            p.ampStart = static_cast<float>(uniform() * 2.0);
            p.ampEnd = static_cast<float>(uniform() * 2.0);
            p.panStart = static_cast<float>(uniform() * 2.4 - 1.2);
            p.panEnd = static_cast<float>(uniform() * 2.4 - 1.2);
            p.windowIndex = static_cast<std::uint16_t>(uniform() * dsp::WindowBank::IndexCount);
            p.sourceVersion = (i % 17 == 0) ? 999u : (p.source == 1 ? ring.view().version : stereoSample.version());
            p.flags = p.increment < 0.0 ? grains::kGrainReverse : 0;
            p.deathFrame = 1 << 30;
            p.birthFrame = (i % 5 == 0) ? static_cast<SamplePosition>(uniform() * 700.0) : 0; // some start mid-segment
            const std::int32_t slot = pool.spawn(p);
            KEEL_REQUIRE(slot >= 0);
            pool.age()[slot] = static_cast<float>(uniform() * static_cast<double>(p.lengthFrames));
        }
        pool.position()[5] = std::numeric_limits<double>::quiet_NaN();
        pool.age()[9] = -3.0f;
        pool.ampStart()[11] = std::numeric_limits<float>::quiet_NaN();
    };
    for (const grains::Interpolation interpolation :
         {grains::Interpolation::Linear, grains::Interpolation::Hermite4, grains::Interpolation::Sinc8, grains::Interpolation::Sinc16}) {
        for (const simd::Target target : {simd::Target::Baseline, simd::Target::Avx2}) {
            if (!simd::isTargetCompiled(target) || !simd::isTargetSupported(target)) {
                continue;
            }
            simd::overrideTarget(target);
            grains::Config config;
            config.maxGrains = kGrains;
            config.grainsPerPartition = 64;
            config.interpolation = interpolation;
            config.maxSources = 2;
            grains::Config scalarConfig = config;
            scalarConfig.batchGrains = false;
            grains::GrainPool poolA;
            grains::GrainPool poolB;
            KEEL_REQUIRE(poolA.allocate(nrt, kGrains).ok());
            KEEL_REQUIRE(poolB.allocate(nrt, kGrains).ok());
            spawnAll(poolA);
            spawnAll(poolB);
            grains::Renderer scalar;
            grains::Renderer batched;
            KEEL_REQUIRE(scalar.prepare(nrt, scalarConfig, 512).ok());
            KEEL_REQUIRE(batched.prepare(nrt, config, 512).ok());
            KEEL_CHECK_FALSE(scalar.batching());
            KEEL_CHECK(batched.batching());
            audio::Buffer<float> outA(nrt, 2, 512);
            audio::Buffer<float> outB(nrt, 2, 512);
            float worst = 0.0f;
            std::size_t sampleMismatches = 0;
            std::size_t stateMismatches = 0;
            SamplePosition segmentStart = 0;
            for (const Frames frames : {Frames{1}, Frames{17}, Frames{64}, Frames{512}, Frames{3}, Frames{128}}) {
                scalar.render(poolA, sources, windows, outA.view(), frames, segmentStart);
                batched.render(poolB, sources, windows, outB.view(), frames, segmentStart);
                segmentStart += static_cast<SamplePosition>(frames);
                float peak = 0.0f;
                for (std::uint32_t c = 0; c < 2; ++c) {
                    for (Frames f = 0; f < frames; ++f) {
                        peak = std::fmax(peak, std::fabs(outA.view().channel(c)[f]));
                    }
                }
                const float tolerance = 2.0e-5f * std::fmax(peak, 1.0e-3f);
                for (std::uint32_t c = 0; c < 2; ++c) {
                    for (Frames f = 0; f < frames; ++f) {
                        const float d = std::fabs(outA.view().channel(c)[f] - outB.view().channel(c)[f]);
                        worst = std::fmax(worst, d / std::fmax(peak, 1.0e-3f));
                        sampleMismatches += d <= tolerance ? 0 : 1;
                    }
                }
                for (std::uint32_t k = 0; k < kGrains; ++k) {
                    const double pa = poolA.position()[k];
                    const double pb = poolB.position()[k];
                    const bool positionOk = (std::isnan(pa) && std::isnan(pb)) || // untouched by both paths so far
                                            std::fabs(pa - pb) <= 1.0e-9 * std::fmax(1.0, std::fabs(pa));
                    const bool ageOk = poolA.age()[k] == poolB.age()[k];
                    const bool flagsOk = poolA.flags()[k] == poolB.flags()[k];
                    if (!positionOk || !ageOk || !flagsOk) {
                        if (stateMismatches < 8) {
                            std::printf("    grain %u, segment of %u frames from %lld (born %lld): position %.6f / %.6f, age %g / %g, flags %u / %u\n",
                                        k, static_cast<unsigned>(frames), static_cast<long long>(segmentStart - static_cast<SamplePosition>(frames)),
                                        static_cast<long long>(poolA.birthFrame()[k]), pa, pb, static_cast<double>(poolA.age()[k]),
                                        static_cast<double>(poolB.age()[k]), static_cast<unsigned>(poolA.flags()[k]),
                                        static_cast<unsigned>(poolB.flags()[k]));
                        }
                        ++stateMismatches;
                    }
                }
            }
            KEEL_CHECK_EQ(sampleMismatches, std::size_t{0});
            KEEL_CHECK_EQ(stateMismatches, std::size_t{0});
            KEEL_CHECK(batched.batchesRendered() > 0u);
            KEEL_CHECK_EQ(scalar.batchesRendered(), std::uint64_t{0});
            constexpr const char* kPolicyNames[] = {"linear", "hermite", "sinc8", "sinc16"};
            std::printf("    %s / %s: worst relative difference %.3g over %llu batches\n",
                        kPolicyNames[static_cast<int>(interpolation)], simd::targetName(target),
                        static_cast<double>(worst), static_cast<unsigned long long>(batched.batchesRendered()));
            simd::clearTargetOverride();
        }
    }
}

KEEL_TEST(grains_live_ring_wraps_and_reads_behind_the_head) {
    const NonRealtime nrt;
    grains::LiveRing ring;
    KEEL_REQUIRE(ring.configure(nrt, 1, 200).ok());
    KEEL_CHECK_EQ(ring.capacity(), 256u);
    std::vector<float> in(300);
    for (std::size_t i = 0; i < in.size(); ++i) {
        in[i] = static_cast<float>(i);
    }
    const float* channels[1] = {in.data()};
    ring.write(channels, 300);
    KEEL_CHECK_EQ(ring.writeHead(), std::int64_t{300});
    const grains::SourceView view = ring.view();
    KEEL_CHECK(view.isRing());
    KEEL_CHECK_EQ(view.channels[0][290 & 255], 290.0f);
    KEEL_CHECK_EQ(view.channels[0][43], 299.0f); // sample 299 overwrote sample 43
    KEEL_CHECK_EQ(view.channels[0][44], 44.0f);  // sample 300 was never written
    ring.clear();
    KEEL_CHECK_EQ(ring.writeHead(), std::int64_t{0});
    KEEL_CHECK_EQ(ring.view().channels[0][43], 0.0f);
}

KEEL_TEST(grains_engine_output_is_independent_of_the_block_plan) {
    const NonRealtime nrt;
    grains::Config config;
    config.maxGrains = 512;
    config.maxStreams = 2;
    config.maxSources = 2;
    grains::GrainEngine engine(config);
    KEEL_REQUIRE(engine.prepare(nrt, kRate, 512, kPeriod, 2).ok());
    const grains::Sample sample = makeSample(nrt, 48000, false);
    const grains::StreamControls stream = cloudControls();
    const std::vector<std::vector<float>> reference = runEngine(nrt, engine, sample, stream, {512}, 24000);
    KEEL_CHECK(peakOf(reference[0]) > 0.05f);
    KEEL_CHECK(peakOf(reference[1]) > 0.05f);
    KEEL_CHECK(engine.activeGrains() > 4u);
    KEEL_CHECK(engine.activeGrains() < 400u); // unsaturated: no steals, so the tails are exact
    for (const std::vector<Frames>& plan : {std::vector<Frames>{1}, std::vector<Frames>{7}, std::vector<Frames>{97}, std::vector<Frames>{3, 129, 511, 2, 32}}) {
        const std::vector<std::vector<float>> actual = runEngine(nrt, engine, sample, stream, plan, 24000);
        KEEL_CHECK_EQ(differences(actual[0], reference[0]), std::size_t{0});
        KEEL_CHECK_EQ(differences(actual[1], reference[1]), std::size_t{0});
    }
}

KEEL_TEST(grains_engine_output_is_independent_of_the_worker_count) {
    const NonRealtime nrt;
    grains::Config config;
    config.maxGrains = 512;
    config.grainsPerPartition = 64; // 8 partitions: 8 tasks
    grains::GrainEngine engine(config);
    KEEL_REQUIRE(engine.prepare(nrt, kRate, 512, kPeriod, 2).ok());
    const grains::Sample sample = makeSample(nrt, 48000, false);
    const grains::StreamControls stream = cloudControls();
    const std::vector<std::vector<float>> reference = runEngine(nrt, engine, sample, stream, {512}, 12000);
    rt::RealtimeThreadContext context(nrt, rt::RealtimeThreadContext::Config{});
    for (const std::uint32_t workers : {0u, 1u, 2u, 4u}) {
        rt::WorkerPool pool(nrt);
        rt::WorkerPool::Config poolConfig;
        poolConfig.workers = workers;
        poolConfig.requireRealtime = false;
        // Deadlines no scheduler delay reaches, on both sides (runEngine's budget and this
        // barrier), so that no job can be abandoned: this test is about results, and abandonment has
        // tests of its own below (grains_an_abandoned_job_keeps_the_engine_off_the_pool_until_it_lets_go
        // and the four after it). The engine runs a job per control period, and a 20 ms budget with
        // the default 500 ms barrier left each of them the convolver's exposure: the test's own
        // normal-priority thread, starved past either deadline, abandons the job and its segment is
        // silent (docs/GRAINS.md section 5).
        poolConfig.barrierNanos = kNoSchedulerDelayReaches;
        if (workers > 0) {
            KEEL_REQUIRE(pool.start(nrt, poolConfig).ok());
        }
        const std::vector<std::vector<float>> actual =
            runEngine(nrt, engine, sample, stream, {512}, 12000, workers > 0 ? &pool : nullptr, &context);
        KEEL_CHECK_EQ(differences(actual[0], reference[0]), std::size_t{0});
        KEEL_CHECK_EQ(differences(actual[1], reference[1]), std::size_t{0});
        if (workers > 0) {
            KEEL_CHECK(engine.executor().stats().parallelBlocks > 0);
            pool.stop(nrt);
        }
    }
}

KEEL_TEST(grains_engine_gain_ramp_snapshot_and_realtime_safety) {
    const NonRealtime nrt;
    grains::Config config;
    config.maxGrains = 256;
    grains::GrainEngine engine(config);
    KEEL_REQUIRE(engine.prepare(nrt, kRate, 512, kPeriod, 2).ok());
    const grains::Sample sample = makeSample(nrt, 48000, false);
    grains::StreamControls stream = cloudControls();
    stream.density = 100.0f;
    // A gain change latched at a tick ramps across the period the same way under both plans.
    audio::Buffer<float> coarse(nrt, 2, 256);
    audio::Buffer<float> fine(nrt, 2, 256);
    for (int pass = 0; pass < 2; ++pass) {
        audio::Buffer<float>& buffer = pass == 0 ? coarse : fine;
        engine.reset();
        engine.setSeed(3);
        engine.sources().set(0, sample.view(kRate));
        engine.setStreamControls(0, stream);
        grains::Controls controls;
        controls.outputGain = 1.0f;
        engine.setControls(controls);
        const Frames block = pass == 0 ? 128 : 8;
        for (Frames at = 0; at < 256; at += block) {
            if (at == 128) {
                controls.outputGain = 0.25f;
                engine.setControls(controls);
            }
            engine.process(buffer.view().slice(at, block), static_cast<SamplePosition>(at));
        }
    }
    for (std::uint32_t c = 0; c < 2; ++c) {
        for (Frames f = 0; f < 256; ++f) {
            KEEL_CHECK_EQ(coarse.view().channel(c)[f], fine.view().channel(c)[f]);
        }
    }
    engine.publishSnapshot();
    const grains::GrainSnapshot& snapshot = engine.latestSnapshot();
    KEEL_CHECK(snapshot.activeGrains > 0u);
    KEEL_CHECK_EQ(snapshot.grains.size(), snapshot.activeGrains < grains::GrainSnapshot::kMaxGrains ? snapshot.activeGrains : grains::GrainSnapshot::kMaxGrains);
    audio::Buffer<float> scratch(nrt, 2, 512);
    KEEL_CHECK_REALTIME_SAFE("grain engine block", [&]() noexcept {
        engine.process(scratch.view(), 4096);
        engine.publishSnapshot();
    });
}

// --- a job given up while a participant is still inside it (docs/GRAINS.md section 5) ----------

namespace {

/// How long a test waits for an order it imposes on its own threads: no scheduler delay reaches it.
constexpr std::uint64_t kImposedOrderNanos = 60'000'000'000;
/// The budget of a block whose job is meant to be abandoned. It passes while the audio thread
/// waits for tasks its worker source holds, so the job is given up whatever the scheduler does.
constexpr std::uint64_t kAbandonBudgetNanos = 2'000'000;

/// A worker source that leaves its job late, as a host's thread pool would that took a level's
/// tasks and then lost its threads. dispatch() marks the level as handed out, runs the first
/// `rendered` tasks itself (on the audio thread, inside dispatch, before any deadline can pass)
/// and returns once a participant of its own is inside the job. The audio thread finds nothing to
/// claim and gives the job up when its budget passes, with the other tasks claimed and not done,
/// so the set stays busy until finish(). It helps once. The participant's thread exists before
/// the first block, because dispatch() runs on the audio thread, which may not start one.
class LateJob final : public rt::WorkerSource {
public:
    LateJob(const NonRealtime& nrt, std::uint32_t rendered)
        : rendered_(rendered), context_(nrt, {}), closingContext_(nrt, {}), thread_([this]() { participate(); }) {}
    ~LateJob() override {
        if (set_ != nullptr && !left_.load(std::memory_order_acquire)) {
            rt::RealtimeScope scope(closingContext_); // a test that stopped early still lets the job go
            letGo(scope.token());
        }
        start_.store(true, std::memory_order_release); // a participant never dispatched leaves at once
        thread_.join();
    }
    LateJob(const LateJob&) = delete;
    LateJob& operator=(const LateJob&) = delete;

    [[nodiscard]] std::uint32_t workerCount() const noexcept override { return 1; }
    [[nodiscard]] bool realtimeReady() const noexcept override { return true; }
    bool dispatch(rt::TaskSet& set, rt::Realtime& rt) noexcept override {
        if (set_ != nullptr) {
            return false;
        }
        set_ = &set;
        job_ = set.job();
        set.hold(1);
        set.closeLevel(0);
        for (std::uint32_t i = 0; i < rendered_ && i < set.levelSize(0); ++i) {
            set.runIndexed(0, i, 1, rt);
        }
        start_.store(true, std::memory_order_release);
        // Back to the audio thread once the participant is inside the job, so that the set is
        // busy from here until finish().
        const std::uint64_t deadline = base::monotonicNanos() + kImposedOrderNanos;
        while (set.participants() == 0) {
            if (base::monotonicNanos() > deadline) {
                gateFailed_.store(true, std::memory_order_release);
                break;
            }
            rt::spinPause();
        }
        return true;
    }

    /// The job lets go. Its late participant was inside the body of every task it held when the
    /// job was given up, so each body runs on from there, as a preempted thread's does when it
    /// gets the processor back (the body of an abandoned job may touch nothing but its own
    /// memory); then the tasks are marked done, which runs no abandoned body again, and the
    /// participant leaves.
    void finish(rt::Realtime& rt) noexcept {
        if (set_ == nullptr) {
            return;
        }
        const rt::TaskFunction function = set_->function();
        const std::span<const std::uint32_t> tasks = set_->levelTasks(0);
        for (std::size_t i = rendered_; i < tasks.size(); ++i) {
            function.run(function.context, tasks[i], 2, rt);
        }
        letGo(rt);
    }
    /// The order the test imposes did not happen (a wait for the participant timed out).
    [[nodiscard]] bool gateFailed() const noexcept { return gateFailed_.load(std::memory_order_acquire); }

private:
    void letGo(rt::Realtime& rt) noexcept {
        for (std::uint32_t i = rendered_; i < set_->levelSize(0); ++i) {
            set_->runIndexed(0, i, 2, rt);
        }
        if (!rt::testing::waitFor(left_, kImposedOrderNanos)) {
            gateFailed_.store(true, std::memory_order_release);
        }
    }
    void participate() noexcept {
        if (!rt::testing::waitFor(start_, 10 * kImposedOrderNanos) || set_ == nullptr) {
            return;
        }
        {
            rt::RealtimeScope scope(context_);
            static_cast<void>(set_->run(1, scope.token(), base::monotonicNanos() + kImposedOrderNanos, job_));
        }
        set_->release();
        left_.store(true, std::memory_order_release);
    }

    std::uint32_t rendered_ = 0;
    rt::RealtimeThreadContext context_;        ///< the participant's
    rt::RealtimeThreadContext closingContext_; ///< the destructor's, on the test's thread
    std::atomic<bool> start_{false};
    std::atomic<bool> left_{false};
    std::atomic<bool> gateFailed_{false};
    rt::TaskSet* set_ = nullptr;
    std::uint64_t job_ = 0;
    std::thread thread_;
};

/// A pool slot by slot: everything a job or the scheduler writes.
struct PoolImage {
    std::uint32_t activeCount = 0;
    std::uint64_t nextSequence = 0;
    std::vector<std::uint8_t> flags;
    std::vector<double> positions;
    std::vector<float> ages;
    std::vector<std::uint64_t> sequences;
    std::vector<SamplePosition> births;
    std::vector<SamplePosition> deaths;
};

PoolImage imageOf(const grains::GrainPool& pool) {
    PoolImage image;
    image.activeCount = pool.activeCount();
    image.nextSequence = pool.nextSequence();
    const std::size_t n = pool.capacity();
    image.flags.assign(pool.flags(), pool.flags() + n);
    image.positions.assign(pool.position(), pool.position() + n);
    image.ages.assign(pool.age(), pool.age() + n);
    image.sequences.assign(pool.sequence(), pool.sequence() + n);
    image.births.assign(pool.birthFrame(), pool.birthFrame() + n);
    image.deaths.assign(pool.deathFrame(), pool.deathFrame() + n);
    return image;
}

/// What changed in a pool between two images, slot by slot: a new grain spawned, a grain freed,
/// a freed grain marked active again, a grain's position, age or flags written.
struct PoolChange {
    std::size_t spawned = 0;
    std::size_t freed = 0;
    std::size_t revived = 0;
    std::size_t written = 0;
    std::size_t writtenNewborns = 0; ///< of `written`: grains spawned at or after a given sequence
};

PoolChange changeBetween(const PoolImage& before, const PoolImage& after, std::uint64_t newbornsFrom = ~std::uint64_t{0}) {
    PoolChange change;
    for (std::size_t k = 0; k < before.flags.size() && k < after.flags.size(); ++k) {
        const bool was = (before.flags[k] & grains::kGrainActive) != 0u;
        const bool is = (after.flags[k] & grains::kGrainActive) != 0u;
        const bool sameGrain = before.sequences[k] == after.sequences[k];
        if (is && !sameGrain) {
            ++change.spawned;
        } else if (is && !was) {
            ++change.revived;
        } else if (was && !is) {
            ++change.freed;
        } else if (is && (std::memcmp(&before.positions[k], &after.positions[k], sizeof(double)) != 0 ||
                          before.ages[k] != after.ages[k] || before.flags[k] != after.flags[k])) {
            ++change.written;
            change.writtenNewborns += after.sequences[k] >= newbornsFrom ? 1u : 0u;
        }
    }
    return change;
}

/// A regular stream with nothing random: a grain every 64 frames on the grid from frame 0, all
/// alike, so an engine started anywhere on that grid places the same grains on the same frames.
grains::StreamControls regularControls() {
    grains::StreamControls s;
    s.active = true;
    s.trigger = grains::TriggerMode::Rate;
    s.rateHz = 750.0f;     // 64 frames at 48 kHz
    s.position = 0.25;     // seconds into the sample
    s.sizeSeconds = 0.02f; // 960 frames: fifteen grains sound at once
    s.gain = 0.5f;
    return s;
}

void startEngine(grains::GrainEngine& engine, const grains::Sample& sample, const grains::StreamControls& stream) {
    engine.reset();
    engine.setSeed(7);
    engine.sources().set(0, sample.view(kRate));
    engine.setStreamControls(0, stream);
}

/// Renders frames [from, to) of `buffer` serially, one control period per block.
void renderPeriods(grains::GrainEngine& engine, audio::Buffer<float>& buffer, Frames from, Frames to) {
    for (Frames at = from; at < to; at += kPeriod) {
        engine.process(buffer.view().slice(at, std::min(kPeriod, to - at)), static_cast<SamplePosition>(at));
    }
}

std::vector<float> framesOf(audio::Buffer<float>& buffer, std::uint32_t channel, Frames from, Frames to) {
    const std::span<const float> samples = buffer.view().channel(channel);
    return std::vector<float>(samples.begin() + from, samples.begin() + to);
}

} // namespace

KEEL_TEST(grains_an_abandoned_job_keeps_the_engine_off_the_pool_until_it_lets_go) {
    // Block 100 (one control period) hands its job to a worker source that leaves it late: the
    // audio thread's 2 ms budget passes and the job is given up while a participant holds every
    // partition. Blocks 101 to 119 run with that participant still inside, the first ten offering
    // the same source and the rest none. Then it resumes inside the partitions it held, and lets
    // go. The engine keeps off the pool all that time (the pool is the job's until its last
    // participant leaves), the resumed partitions touch nothing (their job was given up), and
    // every one of those blocks is silent. Block 120 takes the pool back: every grain sounding
    // then has missed frames and is retired, so from there the output is a fresh engine's on the
    // same grid, sample for sample. Nothing waits on the scheduler, only on the imposed order.
    const NonRealtime nrt;
    grains::Config config;
    config.maxGrains = 64;
    config.maxStreams = 1;
    config.maxSources = 1;
    config.grainsPerPartition = 4; // 16 partitions: 16 tasks
    grains::GrainEngine reference(config);
    grains::GrainEngine engine(config);
    KEEL_REQUIRE(reference.prepare(nrt, kRate, kPeriod, kPeriod, 2).ok());
    KEEL_REQUIRE(engine.prepare(nrt, kRate, kPeriod, kPeriod, 2).ok());
    const grains::Sample sample = makeSample(nrt, 48000, false);
    const grains::StreamControls stream = regularControls();
    constexpr Frames kFrames = 300 * kPeriod;
    constexpr Frames kStalled = 100 * kPeriod;    // the abandoned block
    constexpr Frames kSerialFrom = 111 * kPeriod; // held blocks from here offer no workers
    constexpr Frames kBack = 120 * kPeriod;       // the first block after the job let go, on the 64-frame grid
    audio::Buffer<float> expected(nrt, 2, kFrames);
    startEngine(reference, sample, stream);
    renderPeriods(reference, expected, 0, kFrames);
    audio::Buffer<float> fresh(nrt, 2, kFrames);
    startEngine(reference, sample, stream);
    renderPeriods(reference, fresh, kBack, kFrames);

    LateJob late(nrt, 0);
    rt::RealtimeThreadContext context(nrt, rt::RealtimeThreadContext::Config{});
    audio::Buffer<float> output(nrt, 2, kFrames);
    for (std::uint32_t c = 0; c < 2; ++c) {
        for (Frames f = 0; f < kFrames; ++f) {
            output.view().channel(c)[f] = 1.0f; // silence has to be written
        }
    }
    startEngine(engine, sample, stream);
    PoolImage atAbandon;
    PoolImage beforeLetGo;
    PoolImage afterLetGo;
    bool inFlightBefore = true;
    bool inFlightHeld = false;
    bool inFlightAfter = true;
    std::int64_t shownBefore = -1;
    std::int64_t shownHeld = -1;
    std::int64_t shownLetGo = -1;
    base::Status prepareHeld;
    for (Frames at = 0; at < kFrames; at += kPeriod) {
        if (at == kStalled) {
            inFlightBefore = engine.jobInFlight();
            engine.publishSnapshot();
            shownBefore = engine.latestSnapshot().tickIndex;
        }
        if (at == kBack) { // the images allocate: outside the realtime scopes
            beforeLetGo = imageOf(engine.pool());
            inFlightHeld = engine.jobInFlight();
            prepareHeld = engine.prepare(nrt, kRate, kPeriod, kPeriod, 2); // would free the pool under the job
            engine.publishSnapshot();                                        // would read the positions it writes
            shownHeld = engine.latestSnapshot().tickIndex;
            {
                rt::RealtimeScope scope(context);
                late.finish(scope.token());
            }
            afterLetGo = imageOf(engine.pool());
            inFlightAfter = engine.jobInFlight();
            engine.publishSnapshot(); // the pool is free, but holds grains the next block retires
            shownLetGo = engine.latestSnapshot().tickIndex;
        }
        {
            rt::RealtimeScope scope(context);
            rt::WorkerSource* const workers = at >= kStalled && at < kSerialFrom ? &late : nullptr;
            engine.process(output.view().slice(at, kPeriod), static_cast<SamplePosition>(at), workers, &scope.token(),
                           at == kStalled ? kAbandonBudgetNanos : kImposedOrderNanos);
        }
        if (at == kStalled) {
            atAbandon = imageOf(engine.pool());
        }
    }
    KEEL_REQUIRE(!late.gateFailed());
    KEEL_CHECK_EQ(engine.executor().stats().abandonedBlocks, std::uint64_t{1});
    KEEL_CHECK(atAbandon.activeCount > 10u); // the cloud the job was given up in
    KEEL_CHECK(!inFlightBefore);
    KEEL_CHECK(inFlightHeld);
    KEEL_CHECK(!inFlightAfter);
    KEEL_CHECK(prepareHeld.error().is(base::BaseError::Busy));
    KEEL_CHECK_EQ(shownHeld, shownBefore);  // nothing published while the job held the pool
    KEEL_CHECK_EQ(shownLetGo, shownBefore); // nor before a segment had taken it back
    engine.publishSnapshot();
    KEEL_CHECK(engine.latestSnapshot().tickIndex > shownBefore);
    // The engine kept off the pool while the late job held it: before the fix it spawned and
    // rendered there, and the job then aged grains spawned after it had been given up.
    const PoolChange held = changeBetween(atAbandon, beforeLetGo);
    KEEL_CHECK_EQ(held.spawned, std::size_t{0});
    KEEL_CHECK_EQ(held.freed, std::size_t{0});
    KEEL_CHECK_EQ(held.written, std::size_t{0});
    // The late partitions, resumed inside a job that had been given up, touched nothing.
    const PoolChange resumed = changeBetween(beforeLetGo, afterLetGo, atAbandon.nextSequence);
    KEEL_CHECK_EQ(resumed.written, std::size_t{0});
    KEEL_CHECK_EQ(resumed.writtenNewborns, std::size_t{0});
    KEEL_CHECK_EQ(resumed.revived, std::size_t{0});
    // Nineteen silent blocks held, then one reclaim that retired the whole cloud: every grain had
    // missed the frames since block 100.
    KEEL_CHECK_EQ(engine.stats().heldSegments, std::uint64_t{19});
    KEEL_CHECK_EQ(engine.stats().reclaims, std::uint64_t{1});
    KEEL_CHECK_EQ(engine.stats().retiredGrains, std::uint64_t{atAbandon.activeCount});
    for (std::uint32_t c = 0; c < 2; ++c) {
        KEEL_CHECK_EQ(differences(framesOf(output, c, 0, kStalled), framesOf(expected, c, 0, kStalled)), std::size_t{0});
        KEEL_CHECK_EQ(peakOf(framesOf(output, c, kStalled, kBack)), 0.0f);
        const std::vector<float> after = framesOf(output, c, kBack, kFrames);
        KEEL_CHECK_EQ(differences(after, framesOf(fresh, c, kBack, kFrames)), std::size_t{0});
        KEEL_CHECK(differences(after, framesOf(expected, c, kBack, kFrames)) > 0); // the cloud did restart
    }
}

namespace {

/// Block 150 (one control period) hands its job to a worker source that renders the first two
/// partitions (slots 0 to 31) and holds the other fourteen until the audio thread's 2 ms budget
/// passes; the job lets go before block 151, so no segment is held. Block 151 takes the pool
/// back: the grains of the held partitions missed block 150's frames and are retired, and every
/// other grain plays on with the position, age and flags an engine that never lost a job gives
/// it. Ten blocks later the two pools, matched grain by grain on the birth sequence, differ only
/// by retired grains. The output is the reference's up to block 150 and block 150 is silent. On
/// the batched path or the scalar loop, each with its own partition check.
void checkMissedGrainsRetiredAndTheRestPlayOn(keel::testing::Context& ctx, bool batched) {
    const NonRealtime nrt;
    grains::Config config;
    config.maxGrains = 256;
    config.maxStreams = 1;
    config.maxSources = 1;
    config.grainsPerPartition = 16; // 16 partitions: 16 tasks
    config.batchGrains = batched;
    grains::GrainEngine reference(config);
    grains::GrainEngine engine(config);
    KEEL_REQUIRE(reference.prepare(nrt, kRate, kPeriod, kPeriod, 2).ok());
    KEEL_REQUIRE(engine.prepare(nrt, kRate, kPeriod, kPeriod, 2).ok());
    const grains::Sample sample = makeSample(nrt, 48000, false);
    grains::StreamControls stream = cloudControls();
    stream.density = 2000.0f; // about sixty grains at once, the lowest slots first
    constexpr std::uint32_t kRendered = 2;
    constexpr std::uint32_t kHeldFromSlot = kRendered * 16;
    constexpr Frames kStalled = 150 * kPeriod;
    constexpr Frames kCompared = 161 * kPeriod;
    audio::Buffer<float> expected(nrt, 2, kCompared);
    startEngine(reference, sample, stream);
    renderPeriods(reference, expected, 0, kCompared);
    const PoolImage referencePool = imageOf(reference.pool());

    LateJob late(nrt, kRendered);
    rt::RealtimeThreadContext context(nrt, rt::RealtimeThreadContext::Config{});
    audio::Buffer<float> output(nrt, 2, kCompared);
    for (std::uint32_t c = 0; c < 2; ++c) {
        for (Frames f = 0; f < kCompared; ++f) {
            output.view().channel(c)[f] = 1.0f; // silence has to be written
        }
    }
    startEngine(engine, sample, stream);
    PoolImage atAbandon;
    for (Frames at = 0; at < kCompared; at += kPeriod) {
        {
            rt::RealtimeScope scope(context);
            engine.process(output.view().slice(at, kPeriod), static_cast<SamplePosition>(at), at == kStalled ? &late : nullptr,
                           &scope.token(), at == kStalled ? kAbandonBudgetNanos : kImposedOrderNanos);
        }
        if (at == kStalled) {
            atAbandon = imageOf(engine.pool()); // outside the realtime scope: it allocates
            rt::RealtimeScope scope(context);
            late.finish(scope.token());
        }
    }
    KEEL_REQUIRE(!late.gateFailed());
    KEEL_CHECK_EQ(engine.executor().stats().abandonedBlocks, std::uint64_t{1});
    // The grains the job left behind: those of the held partitions, alive and unfinished.
    std::vector<std::uint64_t> missed;
    std::size_t onSchedule = 0;
    for (std::size_t k = 0; k < atAbandon.flags.size(); ++k) {
        const std::uint8_t flags = atAbandon.flags[k];
        if ((flags & grains::kGrainActive) == 0u || (flags & grains::kGrainDead) != 0u) {
            continue;
        }
        if (k >= kHeldFromSlot) {
            missed.push_back(atAbandon.sequences[k]);
        } else {
            ++onSchedule;
        }
    }
    KEEL_CHECK(missed.size() > 10u);
    KEEL_CHECK(onSchedule > 10u);
    KEEL_CHECK_EQ(engine.stats().heldSegments, std::uint64_t{0});
    KEEL_CHECK_EQ(engine.stats().reclaims, std::uint64_t{1});
    KEEL_CHECK_EQ(engine.stats().retiredGrains, std::uint64_t{missed.size()});
    // Grain by grain: every grain of the engine is the reference's grain of the same birth, to
    // the bit; every grain of the reference it lacks is one it retired.
    const PoolImage pool = imageOf(engine.pool());
    const auto slotOf = [](const PoolImage& image, std::uint64_t sequence) noexcept -> std::size_t {
        for (std::size_t k = 0; k < image.flags.size(); ++k) {
            if ((image.flags[k] & grains::kGrainActive) != 0u && image.sequences[k] == sequence) {
                return k;
            }
        }
        return image.flags.size();
    };
    std::size_t matched = 0;
    std::size_t unmatched = 0;
    std::size_t survivors = 0;
    for (std::size_t k = 0; k < pool.flags.size(); ++k) {
        if ((pool.flags[k] & grains::kGrainActive) == 0u) {
            continue;
        }
        const std::size_t r = slotOf(referencePool, pool.sequences[k]);
        const bool same = r < referencePool.flags.size() && pool.flags[k] == referencePool.flags[r] &&
                          std::memcmp(&pool.positions[k], &referencePool.positions[r], sizeof(double)) == 0 &&
                          pool.ages[k] == referencePool.ages[r] && pool.births[k] == referencePool.births[r] &&
                          pool.deaths[k] == referencePool.deaths[r];
        (same ? matched : unmatched) += 1;
        survivors += pool.sequences[k] < atAbandon.nextSequence ? 1u : 0u;
    }
    std::size_t lacking = 0;
    std::size_t lackingUnretired = 0;
    for (std::size_t r = 0; r < referencePool.flags.size(); ++r) {
        if ((referencePool.flags[r] & grains::kGrainActive) == 0u || slotOf(pool, referencePool.sequences[r]) < pool.flags.size()) {
            continue;
        }
        ++lacking;
        lackingUnretired += std::find(missed.begin(), missed.end(), referencePool.sequences[r]) == missed.end() ? 1u : 0u;
    }
    KEEL_CHECK(matched > 20u);
    KEEL_CHECK_EQ(unmatched, std::size_t{0});
    KEEL_CHECK(survivors > 5u); // grains from before block 150 that played on
    KEEL_CHECK(lacking > 0u);   // retired grains the reference still sounds
    KEEL_CHECK_EQ(lackingUnretired, std::size_t{0});
    for (std::uint32_t c = 0; c < 2; ++c) {
        KEEL_CHECK_EQ(differences(framesOf(output, c, 0, kStalled), framesOf(expected, c, 0, kStalled)), std::size_t{0});
        KEEL_CHECK_EQ(peakOf(framesOf(output, c, kStalled, kStalled + kPeriod)), 0.0f);
        KEEL_CHECK(peakOf(framesOf(output, c, kStalled + kPeriod, kCompared)) > 0.01f);
    }
}

} // namespace

KEEL_TEST(grains_after_an_abandoned_job_the_grains_that_missed_frames_are_retired_and_the_rest_play_on) {
    checkMissedGrainsRetiredAndTheRestPlayOn(ctx, true);
}

KEEL_TEST(grains_after_an_abandoned_job_the_scalar_loop_stops_and_retires_alike) {
    checkMissedGrainsRetiredAndTheRestPlayOn(ctx, false);
}

KEEL_TEST(grains_after_a_held_stall_the_new_grains_are_an_uninterrupted_engines_to_the_bit) {
    // A random cloud. Block 150's job is given up with every partition held, and the job keeps the
    // pool through blocks 151 to 159; block 160 takes it back and retires the whole cloud, every
    // grain having missed frames. The schedules advanced through the held blocks, so the grains
    // born from block 160 on land on the frames an engine that never lost a job gives them, with
    // its randomness: matched on the birth frame fifteen blocks later, each is that engine's grain
    // to the bit, and none is missing or extra. A schedule that stood still while the pool was
    // held would place its overdue births all at block 160's first frame.
    const NonRealtime nrt;
    grains::Config config;
    config.maxGrains = 256;
    config.maxStreams = 1;
    config.maxSources = 1;
    config.grainsPerPartition = 16;
    grains::GrainEngine reference(config);
    grains::GrainEngine engine(config);
    KEEL_REQUIRE(reference.prepare(nrt, kRate, kPeriod, kPeriod, 2).ok());
    KEEL_REQUIRE(engine.prepare(nrt, kRate, kPeriod, kPeriod, 2).ok());
    const grains::Sample sample = makeSample(nrt, 48000, false);
    grains::StreamControls stream = cloudControls();
    stream.density = 2000.0f; // a birth every 24 frames, jittered by half that: no two share a frame
    constexpr Frames kStalled = 150 * kPeriod;
    constexpr Frames kBack = 160 * kPeriod;
    constexpr Frames kCompared = 175 * kPeriod;
    audio::Buffer<float> expected(nrt, 2, kCompared);
    startEngine(reference, sample, stream);
    renderPeriods(reference, expected, 0, kCompared);
    const PoolImage referencePool = imageOf(reference.pool());

    LateJob late(nrt, 0);
    rt::RealtimeThreadContext context(nrt, rt::RealtimeThreadContext::Config{});
    audio::Buffer<float> output(nrt, 2, kCompared);
    startEngine(engine, sample, stream);
    PoolImage atAbandon;
    for (Frames at = 0; at < kCompared; at += kPeriod) {
        if (at == kBack) {
            rt::RealtimeScope scope(context);
            late.finish(scope.token());
        }
        {
            rt::RealtimeScope scope(context);
            engine.process(output.view().slice(at, kPeriod), static_cast<SamplePosition>(at), at == kStalled ? &late : nullptr,
                           &scope.token(), at == kStalled ? kAbandonBudgetNanos : kImposedOrderNanos);
        }
        if (at == kStalled) {
            atAbandon = imageOf(engine.pool());
        }
    }
    KEEL_REQUIRE(!late.gateFailed());
    KEEL_CHECK_EQ(engine.stats().heldSegments, std::uint64_t{9});
    KEEL_CHECK_EQ(engine.stats().reclaims, std::uint64_t{1});
    KEEL_CHECK_EQ(engine.stats().retiredGrains, std::uint64_t{atAbandon.activeCount});
    const PoolImage pool = imageOf(engine.pool());
    std::size_t bornBefore = 0;
    std::size_t matched = 0;
    std::size_t unmatched = 0;
    for (std::size_t k = 0; k < pool.flags.size(); ++k) {
        if ((pool.flags[k] & grains::kGrainActive) == 0u) {
            continue;
        }
        bornBefore += pool.births[k] < static_cast<SamplePosition>(kBack) ? 1u : 0u;
        std::size_t r = referencePool.flags.size();
        for (std::size_t j = 0; j < referencePool.flags.size(); ++j) {
            if ((referencePool.flags[j] & grains::kGrainActive) != 0u && referencePool.births[j] == pool.births[k]) {
                r = j;
                break;
            }
        }
        const bool same = r < referencePool.flags.size() && pool.flags[k] == referencePool.flags[r] &&
                          std::memcmp(&pool.positions[k], &referencePool.positions[r], sizeof(double)) == 0 &&
                          pool.ages[k] == referencePool.ages[r] && pool.deaths[k] == referencePool.deaths[r];
        (same ? matched : unmatched) += 1;
    }
    std::size_t referenceBornSince = 0;
    for (std::size_t j = 0; j < referencePool.flags.size(); ++j) {
        const bool active = (referencePool.flags[j] & grains::kGrainActive) != 0u;
        referenceBornSince += active && referencePool.births[j] >= static_cast<SamplePosition>(kBack) ? 1u : 0u;
    }
    KEEL_CHECK_EQ(bornBefore, std::size_t{0});
    KEEL_CHECK(matched > 10u); // a birth every 24 frames on average: about 20 in the 480 frames compared
    KEEL_CHECK_EQ(unmatched, std::size_t{0});
    KEEL_CHECK_EQ(matched, referenceBornSince);
}

KEEL_TEST(grains_a_reset_while_a_late_job_holds_the_pool_clears_it_when_the_job_lets_go) {
    // A product resets the engine while an abandoned job's participant is still inside it. The
    // lanes, events and controls reset at once; the pool stays the job's until it lets go, and is
    // cleared then rather than harvested, so no grain from before the reset sounds again. Births
    // resume on the grid the lanes armed at after the reset.
    const NonRealtime nrt;
    grains::Config config;
    config.maxGrains = 64;
    config.maxStreams = 1;
    config.maxSources = 1;
    config.grainsPerPartition = 4;
    grains::GrainEngine engine(config);
    KEEL_REQUIRE(engine.prepare(nrt, kRate, kPeriod, kPeriod, 2).ok());
    const grains::Sample sample = makeSample(nrt, 48000, false);
    const grains::StreamControls stream = regularControls();
    constexpr Frames kStalled = 50 * kPeriod;
    constexpr Frames kBack = 55 * kPeriod;
    constexpr Frames kFrames = 80 * kPeriod;
    LateJob late(nrt, 0);
    rt::RealtimeThreadContext context(nrt, rt::RealtimeThreadContext::Config{});
    audio::Buffer<float> output(nrt, 2, kFrames);
    startEngine(engine, sample, stream);
    PoolImage atAbandon;
    PoolImage afterReset;
    PoolImage beforeLetGo;
    for (Frames at = 0; at < kFrames; at += kPeriod) {
        if (at == kBack) {
            beforeLetGo = imageOf(engine.pool());
            rt::RealtimeScope scope(context);
            late.finish(scope.token());
        }
        {
            rt::RealtimeScope scope(context);
            engine.process(output.view().slice(at, kPeriod), static_cast<SamplePosition>(at), at == kStalled ? &late : nullptr,
                           &scope.token(), at == kStalled ? kAbandonBudgetNanos : kImposedOrderNanos);
        }
        if (at == kStalled) {
            atAbandon = imageOf(engine.pool());
            startEngine(engine, sample, stream); // the product's reset: reset(), then its seed, source and lane again
            afterReset = imageOf(engine.pool());
        }
    }
    KEEL_REQUIRE(!late.gateFailed());
    const PoolChange reset = changeBetween(atAbandon, afterReset);
    KEEL_CHECK_EQ(reset.freed, std::size_t{0}); // the job's until it lets go
    KEEL_CHECK_EQ(reset.written, std::size_t{0});
    const PoolChange held = changeBetween(atAbandon, beforeLetGo);
    KEEL_CHECK_EQ(held.spawned + held.freed + held.written, std::size_t{0});
    KEEL_CHECK_EQ(engine.stats().heldSegments, std::uint64_t{4});
    KEEL_CHECK_EQ(engine.stats().reclaims, std::uint64_t{1});
    KEEL_CHECK_EQ(engine.stats().retiredGrains, std::uint64_t{0}); // cleared, not harvested
    const PoolImage after = imageOf(engine.pool());
    SamplePosition firstBirth = std::numeric_limits<SamplePosition>::max();
    std::size_t fromBefore = 0;
    for (std::size_t k = 0; k < after.flags.size(); ++k) {
        if ((after.flags[k] & grains::kGrainActive) != 0u) {
            firstBirth = std::min(firstBirth, after.births[k]);
            fromBefore += after.sequences[k] < atAbandon.nextSequence ? 1u : 0u;
        }
    }
    KEEL_CHECK(after.activeCount > 10u);
    KEEL_CHECK_EQ(fromBefore, std::size_t{0});
    // The lanes armed at block 51, the first after the reset; its births and block 53's were
    // dropped while the job held the pool, and block 55's is the first that sounds.
    KEEL_CHECK_EQ(firstBirth, static_cast<SamplePosition>(kBack));
    for (std::uint32_t c = 0; c < 2; ++c) {
        KEEL_CHECK_EQ(peakOf(framesOf(output, c, kStalled, kBack)), 0.0f);
        KEEL_CHECK(peakOf(framesOf(output, c, kBack, kFrames)) > 0.01f);
    }
}
