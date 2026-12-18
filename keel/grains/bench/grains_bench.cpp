// Grains per core (ROADMAP M12): the engine at a steady cloud of ~1 000 and ~4 000 active grains
// through one stereo block of 2 x 512 frames, per interpolation policy and with worker pools;
// the items column is the active grain count, so ns per item-frame is the cost of one grain
// for one frame. Plus the scheduler alone: sixteen dense streams per control tick.

#include <keel/audio/buffer.hpp>
#include <keel/bench/bench.hpp>
#include <keel/grains/engine.hpp>
#include <keel/rt/realtime.hpp>
#include <keel/rt/worker_pool.hpp>

#include <cmath>
#include <cstdint>
#include <numbers>

using namespace keel;
using keel::base::Frames;
using keel::base::NonRealtime;

namespace {

constexpr double kRate = 48000.0;
constexpr Frames kBlock = 512;

struct Rig {
    NonRealtime nrt;
    grains::Config config;
    grains::GrainEngine engine;
    grains::Sample sample;
    audio::Buffer<float> out;
    base::SamplePosition position = 0;

    Rig(std::uint32_t targetGrains, grains::Interpolation interpolation, std::uint32_t grainsPerPartition = 128,
        bool batch = true)
        : engine([&] {
              config.maxGrains = targetGrains + targetGrains / 4;
              config.maxStreams = 4;
              config.interpolation = interpolation;
              config.grainsPerPartition = grainsPerPartition;
              config.batchGrains = batch;
              return config;
          }()),
          out(nrt, 2, kBlock) {
        static_cast<void>(engine.prepare(nrt, kRate, kBlock, 32, 2));
        static_cast<void>(sample.configure(nrt, 1, 96000, kRate));
        std::span<float> data = sample.channel(0);
        for (std::size_t i = 0; i < data.size(); ++i) {
            data[i] = 0.5f * static_cast<float>(std::sin(2.0 * std::numbers::pi * 220.0 * static_cast<double>(i) / kRate));
        }
        engine.setSeed(11);
        engine.sources().set(0, sample.view(kRate));
        grains::Controls controls;
        controls.maxActiveGrains = config.maxGrains;
        engine.setControls(controls);
        // A steady state of `targetGrains` grains: density x size == target, spread over 4 streams.
        grains::StreamControls s;
        s.active = true;
        s.trigger = grains::TriggerMode::Density;
        s.sizeSeconds = 0.25f;
        s.density = static_cast<float>(targetGrains) / (4.0f * s.sizeSeconds);
        s.positionMode = grains::PositionMode::RandomInRegion;
        s.pitchRandomSemitones = 7.0f;
        s.panRandom = 1.0f;
        s.triggerJitter = 0.3f;
        for (std::uint32_t lane = 0; lane < 4; ++lane) {
            engine.setStreamControls(lane, s);
        }
        for (int warm = 0; warm < 40; ++warm) { // 0.4 s: the cloud reaches its steady state
            step(nullptr, nullptr);
        }
    }

    void step(rt::WorkerSource* workers, rt::Realtime* rt) noexcept {
        engine.process(out.view(), position, workers, rt, 20'000'000);
        position += kBlock;
    }
};

void benchEngine(bench::State& state, std::uint32_t targetGrains, grains::Interpolation interpolation, bool batch = true) {
    Rig rig(targetGrains, interpolation, 128, batch);
    state.setFrames(kBlock).setSampleRate(kRate).setItems(rig.engine.activeGrains());
    state.measure([&]() noexcept {
        rig.step(nullptr, nullptr);
        bench::doNotOptimize(rig.out.view().channel(0)[3]);
    });
}

void benchEngineWorkers(bench::State& state, std::uint32_t targetGrains, std::uint32_t workers) {
    Rig rig(targetGrains, grains::Interpolation::Hermite4, 128);
    rt::RealtimeThreadContext context(rig.nrt, rt::RealtimeThreadContext::Config{});
    rt::WorkerPool pool(rig.nrt);
    rt::WorkerPool::Config poolConfig;
    poolConfig.workers = workers;
    poolConfig.requireRealtime = false;
    if (workers > 0 && !pool.start(rig.nrt, poolConfig).ok()) {
        return;
    }
    state.setFrames(kBlock).setSampleRate(kRate).setItems(rig.engine.activeGrains());
    state.measure([&]() noexcept {
        rt::RealtimeScope scope(context);
        rig.step(workers > 0 ? &pool : nullptr, &scope.token());
        bench::doNotOptimize(rig.out.view().channel(0)[3]);
    });
    if (workers > 0) {
        pool.stop(rig.nrt);
    }
}

} // namespace

KEEL_BENCH(grains_engine_1000_grains_2x512_linear) { benchEngine(state, 1000, grains::Interpolation::Linear); }
KEEL_BENCH(grains_engine_1000_grains_2x512_hermite) { benchEngine(state, 1000, grains::Interpolation::Hermite4); }
KEEL_BENCH(grains_engine_1000_grains_2x512_sinc8) { benchEngine(state, 1000, grains::Interpolation::Sinc8); }
KEEL_BENCH(grains_engine_1000_grains_2x512_sinc16) { benchEngine(state, 1000, grains::Interpolation::Sinc16); }
/// The scalar sinc loops for the same cloud (the batched sinc editions arrived in M29).
KEEL_BENCH(grains_engine_1000_grains_2x512_sinc8_scalar) { benchEngine(state, 1000, grains::Interpolation::Sinc8, false); }
KEEL_BENCH(grains_engine_1000_grains_2x512_sinc16_scalar) { benchEngine(state, 1000, grains::Interpolation::Sinc16, false); }
/// The scalar reference loop for the same cloud (Config::batchGrains off).
KEEL_BENCH(grains_engine_1000_grains_2x512_hermite_scalar) { benchEngine(state, 1000, grains::Interpolation::Hermite4, false); }
KEEL_BENCH(grains_engine_4000_grains_2x512_hermite) { benchEngine(state, 4000, grains::Interpolation::Hermite4); }
KEEL_BENCH(grains_engine_4000_grains_2x512_serial) { benchEngineWorkers(state, 4000, 0); }
KEEL_BENCH(grains_engine_4000_grains_2x512_2_workers) { benchEngineWorkers(state, 4000, 2); }
KEEL_BENCH(grains_engine_4000_grains_2x512_4_workers) { benchEngineWorkers(state, 4000, 4); }
KEEL_BENCH(grains_engine_4000_grains_2x512_8_workers) { benchEngineWorkers(state, 4000, 8); }

KEEL_BENCH(grains_scheduler_16_streams_tick_32) {
    NonRealtime nrt;
    grains::Config config;
    config.maxGrains = 4096;
    config.maxStreams = 16;
    grains::GrainPool pool;
    grains::Scheduler scheduler;
    grains::SourceViews sources;
    grains::Sample sample;
    if (!pool.allocate(nrt, 4096).ok() || !scheduler.prepare(nrt, config, kRate, 32).ok() || !sources.configure(nrt, 1).ok() ||
        !sample.configure(nrt, 1, 48000, kRate).ok()) {
        return;
    }
    sources.set(0, sample.view(kRate));
    grains::StreamControls s;
    s.active = true;
    s.density = 500.0f;
    s.sizeSeconds = 0.02f;
    s.positionMode = grains::PositionMode::RandomInRegion;
    s.pitchRandomSemitones = 3.0f;
    s.triggerJitter = 0.5f;
    for (std::uint32_t lane = 0; lane < 16; ++lane) {
        scheduler.setStreamControls(lane, s);
    }
    grains::Controls controls;
    base::SamplePosition at = 0;
    state.setFrames(32).setSampleRate(kRate).setItems(16);
    state.measure([&]() noexcept {
        static_cast<void>(scheduler.harvest(pool, at));
        scheduler.tick(grains::Segment{at, 32, at / 32}, controls, sources, pool);
        at += 32;
        bench::doNotOptimize(pool.activeCount());
    });
}
