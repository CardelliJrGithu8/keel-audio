// Standalone adapter overhead: the block assembly around Instance::process, and MIDI to events.

#include <keel/audio/buffer.hpp>
#include <keel/base/clock.hpp>
#include <keel/bench/bench.hpp>
#include <keel/devices/null_backend.hpp>
#include <keel/formats/standalone/host.hpp>
#include <keel/processor/testing/gain_model.hpp>
#include <keel/rt/scope.hpp>

#include <memory>

using namespace keel;
using namespace keel::formats::standalone;

namespace {

struct Rig {
    const base::NonRealtime nrt;
    std::unique_ptr<Host> host;
    rt::RealtimeThreadContext context;
    audio::Buffer<float> in;
    audio::Buffer<float> out;

    Rig() : context(nrt, rt::RealtimeThreadContext::Config{}), in(nrt, 2, 512), out(nrt, 2, 512) {
        devices::NullBackendOptions options;
        options.paced = false;
        options.bufferFrames = 512;
        auto manager = std::make_unique<devices::DeviceManager>();
        manager->addAudioBackend(std::make_unique<devices::NullAudioBackend>(options));
        host = std::make_unique<Host>(nrt, HostOptions{}, std::move(manager));
        static_cast<void>(host->createInstance(&makeInstance<processor::testing::GainModel>));
        devices::StreamConfig config;
        config.inputDevice = devices::NullAudioBackend::kInputId;
        static_cast<void>(host->openStream(config));
    }

    void render(base::SamplePosition position) noexcept {
        rt::RealtimeScope scope(context, 10'000'000);
        devices::StreamBlock block;
        block.input = in.constView();
        block.output = out.view();
        block.frames = 512;
        block.position = position;
        block.budgetNanos = 10'000'000;
        block.rt = &scope.token();
        host->render(block);
    }
};

} // namespace

KEEL_BENCH(standalone_render_gain_2x512) {
    Rig rig;
    if (!rig.host->streamRunning()) {
        return;
    }
    base::SamplePosition position = 0;
    state.setFrames(512).setSampleRate(48000.0);
    state.measure([&]() noexcept {
        rig.render(position);
        position += 512;
    });
}

KEEL_BENCH(standalone_midi_64_messages_to_events) {
    Rig rig;
    if (!rig.host->streamRunning()) {
        return;
    }
    base::SamplePosition position = 0;
    state.setItems(64);
    state.measure([&]() noexcept {
        const std::uint64_t now = base::monotonicNanos();
        for (std::uint32_t i = 0; i < 64; ++i) {
            devices::MidiMessage m;
            m.bytes[0] = static_cast<std::uint8_t>((i % 2 == 0) ? 0x90 : 0x80);
            m.bytes[1] = static_cast<std::uint8_t>(60 + (i % 12));
            m.bytes[2] = 100;
            m.size = 3;
            m.timestampNanos = now - (64 - i) * 50'000;
            rig.host->midiReceived(m);
        }
        rig.render(position);
        position += 512;
    });
}
