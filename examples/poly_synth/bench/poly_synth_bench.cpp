// Poly synth: voices per core (ns per voice-frame) with the batched and the scalar voices, the
// batch kernel alone, and note storms through the whole product.

#include <keel/bench/bench.hpp>
#include <keel/examples/detail/voice_kernels.hpp>
#include <keel/examples/poly_synth.hpp>
#include <keel/processor/testing/host.hpp>
#include <keel/rt/worker_pool.hpp>

#include <cmath>
#include <vector>

using namespace keel;
using keel::examples::PolySynth;

namespace {

struct Link final : processor::HostLink {};

events::NoteId note(std::int16_t key) {
    events::NoteId n;
    n.port = 0;
    n.channel = 0;
    n.key = key;
    return n;
}

struct Rig {
    const base::NonRealtime nrt;
    Link link;
    processor::testing::Host host;
    base::SamplePosition position = 0;
    Rig() : host(nrt, processor::Instance::create<PolySynth>(nrt, link), 1024) { static_cast<void>(host.configure(48000.0, 512)); }
    void hold(std::uint32_t voices) {
        for (std::uint32_t v = 0; v < voices; ++v) {
            static_cast<void>(host.eventsIn().push(events::Event::makeNoteOn(0, note(static_cast<std::int16_t>(36 + v)), 0.8f)));
        }
        static_cast<void>(host.process(512, position));
        position += 512;
    }
};

} // namespace

KEEL_BENCH(poly_synth_16_voices_2x512) {
    Rig rig;
    rig.hold(16);
    state.setFrames(512).setSampleRate(48000.0).setItems(16);
    state.measure([&]() noexcept {
        static_cast<void>(rig.host.process(512, rig.position));
        rig.position += 512;
    });
}

KEEL_BENCH(poly_synth_32_voices_2x512) {
    Rig rig;
    rig.hold(32);
    state.setFrames(512).setSampleRate(48000.0).setItems(32);
    state.measure([&]() noexcept {
        static_cast<void>(rig.host.process(512, rig.position));
        rig.position += 512;
    });
}

KEEL_BENCH(poly_synth_32_voices_2x512_scalar) {
    Rig rig;
    rig.host.instance().modelAs<PolySynth>()->setBatching(false);
    rig.hold(32);
    state.setFrames(512).setSampleRate(48000.0).setItems(32);
    state.measure([&]() noexcept {
        static_cast<void>(rig.host.process(512, rig.position));
        rig.position += 512;
    });
}

KEEL_BENCH(poly_synth_voice_batch_saw_8_voices_512_frames) {
    // The kernel alone: eight sawtooth voices through their filters into a stereo mix.
    using keel::examples::detail::VoiceBatch;
    VoiceBatch batch{};
    batch.oscillator.waveform = dsp::Waveform::Saw;
    for (int lane = 0; lane < VoiceBatch::kLanes; ++lane) {
        batch.oscillator.set(lane, 110.0 * std::exp2(lane / 12.0), 48000.0);
        batch.filter.set(lane, 2000.0 + 100.0 * lane, 0.8, 48000.0);
        batch.left[lane] = 0.5f;
        batch.right[lane] = 0.5f;
    }
    std::vector<float> left(512, 0.0f);
    std::vector<float> right(512, 0.0f);
    const keel::examples::detail::VoiceKernels& kernels = keel::examples::detail::voiceKernels();
    state.setFrames(512).setSampleRate(48000.0).setItems(8 * 512);
    state.measure([&]() noexcept { kernels.render[static_cast<int>(dsp::Waveform::Saw)](batch, left.data(), right.data(), 0, 512); });
}

KEEL_BENCH(poly_synth_note_storm_64_per_block) {
    Rig rig;
    std::int16_t key = 36;
    state.setFrames(512).setSampleRate(48000.0).setItems(64);
    state.measure([&]() noexcept {
        for (int i = 0; i < 64; ++i) {
            static_cast<void>(rig.host.eventsIn().push(events::Event::makeNoteOn(static_cast<base::Frames>(i * 4), note(key), 0.8f)));
            static_cast<void>(rig.host.eventsIn().push(events::Event::makeNoteOff(static_cast<base::Frames>(i * 4 + 2), note(key), 0.5f)));
            key = static_cast<std::int16_t>(key >= 96 ? 36 : key + 1);
        }
        static_cast<void>(rig.host.process(512, rig.position));
        rig.position += 512;
    });
}

namespace {

void runWithWorkers(bench::State& state, std::uint32_t workers) {
    Rig rig;
    rig.hold(32);
    rt::WorkerPool pool(rig.nrt);
    rt::WorkerPool::Config config;
    config.workers = workers;
    config.requireRealtime = false; // measured with whatever scheduling the machine grants
    static_cast<void>(pool.start(rig.nrt, config));
    rig.host.setWorkers(&pool);
    state.setFrames(512).setSampleRate(48000.0).setItems(32);
    state.measure([&]() noexcept {
        static_cast<void>(rig.host.process(512, rig.position));
        rig.position += 512;
    });
    rig.host.setWorkers(nullptr);
    pool.stop(rig.nrt);
}

} // namespace

KEEL_BENCH(poly_synth_32_voices_2x512_1_worker) { runWithWorkers(state, 1); }
KEEL_BENCH(poly_synth_32_voices_2x512_2_workers) { runWithWorkers(state, 2); }
KEEL_BENCH(poly_synth_32_voices_2x512_3_workers) { runWithWorkers(state, 3); }
KEEL_BENCH(poly_synth_32_voices_2x512_7_workers) { runWithWorkers(state, 7); }
