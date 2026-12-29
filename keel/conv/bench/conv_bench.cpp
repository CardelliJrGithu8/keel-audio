// Convolution per block (ROADMAP M13): mono responses of 4 096, 32 768 and 262 144 taps and a
// true-stereo 32 768-tap matrix through one block of 2 x 512 frames, serially and with workers.
// The budget column is the share of realtime at 48 kHz; the worst block of a run (the one in
// which the largest level completes a chunk) is the p99 column.

#include <keel/bench/bench.hpp>
#include <keel/conv/convolver.hpp>
#include <keel/conv/impulse_response.hpp>
#include <keel/rt/realtime.hpp>
#include <keel/rt/scope.hpp>
#include <keel/rt/worker_pool.hpp>

#include <cmath>
#include <cstdint>
#include <vector>

using namespace keel;
using keel::base::Frames;
using keel::base::NonRealtime;

namespace {

constexpr double kRate = 48000.0;
constexpr Frames kBlock = 512;

std::vector<float> roomResponse(std::size_t taps, uint32_t seed) {
    std::vector<float> ir(taps);
    uint32_t state = seed;
    for (std::size_t i = 0; i < taps; ++i) {
        state = state * 1664525u + 1013904223u;
        const float noise = static_cast<float>(state >> 8) / 8388608.0f - 1.0f;
        ir[i] = noise * static_cast<float>(std::exp(-6.0 * static_cast<double>(i) / static_cast<double>(taps)));
    }
    return ir;
}

struct Rig {
    NonRealtime nrt;
    conv::Scheme scheme;
    conv::ImpulseResponse ir;
    conv::Convolver engine;
    std::vector<std::vector<float>> in;
    std::vector<std::vector<float>> out;
    std::vector<const float*> inPointers;
    std::vector<float*> outPointers;
    bool ready = false;

    Rig(std::uint32_t taps, std::uint32_t inputs, std::uint32_t outputs) : scheme(conv::Scheme::standard(128, taps)) {
        ready = ir.configure(nrt, scheme, inputs, outputs, taps, kRate).ok();
        for (std::uint32_t i = 0; i < inputs && ready; ++i) {
            for (std::uint32_t o = 0; o < outputs && ready; ++o) {
                ready = ir.setChannel(nrt, i, o, roomResponse(taps, 7 + i * 4 + o)).ok();
            }
        }
        ready = ready && engine.prepare(nrt, scheme, inputs, outputs, kBlock).ok();
        in.assign(inputs, std::vector<float>(kBlock));
        out.assign(outputs, std::vector<float>(kBlock));
        for (std::uint32_t i = 0; i < inputs; ++i) {
            for (Frames f = 0; f < kBlock; ++f) {
                in[i][f] = 0.5f * std::sin(0.037f * static_cast<float>(f + i));
            }
            inPointers.push_back(in[i].data());
        }
        for (std::uint32_t o = 0; o < outputs; ++o) {
            outPointers.push_back(out[o].data());
        }
        engine.setImpulseResponse(&ir);
    }

    void step(rt::WorkerSource* workers, rt::Realtime* rt) noexcept {
        engine.process(inPointers.data(), outPointers.data(), kBlock, workers, rt, 20'000'000);
    }
};

void benchSerial(bench::State& state, std::uint32_t taps, std::uint32_t inputs, std::uint32_t outputs) {
    Rig rig(taps, inputs, outputs);
    if (!rig.ready) {
        return;
    }
    for (int warm = 0; warm < 64; ++warm) {
        rig.step(nullptr, nullptr);
    }
    state.setFrames(kBlock).setSampleRate(kRate);
    state.measure([&]() noexcept {
        rig.step(nullptr, nullptr);
        bench::doNotOptimize(rig.out[0][3]);
    });
}

void benchWorkers(bench::State& state, std::uint32_t taps, std::uint32_t workers) {
    Rig rig(taps, 2, 2);
    if (!rig.ready) {
        return;
    }
    rt::RealtimeThreadContext context(rig.nrt, rt::RealtimeThreadContext::Config{});
    rt::WorkerPool pool(rig.nrt);
    rt::WorkerPool::Config config;
    config.workers = workers;
    config.requireRealtime = false;
    if (workers > 0 && !pool.start(rig.nrt, config).ok()) {
        return;
    }
    for (int warm = 0; warm < 64; ++warm) {
        rt::RealtimeScope scope(context);
        rig.step(workers > 0 ? &pool : nullptr, &scope.token());
    }
    state.setFrames(kBlock).setSampleRate(kRate);
    state.measure([&]() noexcept {
        rt::RealtimeScope scope(context);
        rig.step(workers > 0 ? &pool : nullptr, &scope.token());
        bench::doNotOptimize(rig.out[0][3]);
    });
    if (workers > 0) {
        pool.stop(rig.nrt);
    }
}

} // namespace

KEEL_BENCH(conv_mono_4096_taps_2x512) { benchSerial(state, 4096, 1, 1); }
KEEL_BENCH(conv_mono_32768_taps_2x512) { benchSerial(state, 32768, 1, 1); }
KEEL_BENCH(conv_mono_262144_taps_2x512) { benchSerial(state, 262144, 1, 1); }
KEEL_BENCH(conv_true_stereo_32768_taps_2x512) { benchSerial(state, 32768, 2, 2); }
KEEL_BENCH(conv_true_stereo_262144_taps_2x512_serial) { benchWorkers(state, 262144, 0); }
KEEL_BENCH(conv_true_stereo_262144_taps_2x512_2_workers) { benchWorkers(state, 262144, 2); }
KEEL_BENCH(conv_true_stereo_262144_taps_2x512_4_workers) { benchWorkers(state, 262144, 4); }
