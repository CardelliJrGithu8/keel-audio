// Spectral freeze: the whole product per block, live (the identity through the STFT), frozen
// (the vocoder re-synthesising the held frame) and frozen with a pitch shift.

#include <keel/bench/bench.hpp>
#include <keel/examples/spectral_freeze.hpp>
#include <keel/processor/testing/host.hpp>

#include <cmath>

using namespace keel;
using keel::examples::SpectralFreeze;

namespace {

struct Link final : processor::HostLink {};

struct Rig {
    const base::NonRealtime nrt;
    Link link;
    processor::testing::Host host;
    base::SamplePosition position = 0;

    Rig() : host(nrt, processor::Instance::create<SpectralFreeze>(nrt, link), 1024) {
        static_cast<void>(host.configure(48000.0, 512));
        audio::View<float> in = host.input();
        for (std::uint32_t c = 0; c < in.numChannels(); ++c) {
            float* data = in.data(c);
            for (std::uint32_t i = 0; i < 512; ++i) {
                data[i] = 0.4f * std::sin(0.05f * static_cast<float>(i)) + 0.2f * std::sin(0.31f * static_cast<float>(i));
            }
        }
    }
    void set(params::Id id, float plain) {
        const std::uint32_t index = host.instance().parameters().indexOf(id).value_or(0);
        host.pushAutomation(0, index, plain);
    }
    void run() noexcept {
        static_cast<void>(host.process(512, position));
        position += 512;
    }
};

} // namespace

KEEL_BENCH(spectral_freeze_live_2x512) {
    Rig rig;
    rig.run();
    state.setFrames(512).setSampleRate(48000.0);
    state.measure([&]() noexcept { rig.run(); });
}

KEEL_BENCH(spectral_freeze_frozen_2x512) {
    Rig rig;
    rig.set(SpectralFreeze::kFreezeId, 1.0f);
    for (int i = 0; i < 8; ++i) {
        rig.run();
    }
    state.setFrames(512).setSampleRate(48000.0);
    state.measure([&]() noexcept { rig.run(); });
}

KEEL_BENCH(spectral_freeze_frozen_shifted_2x512) {
    Rig rig;
    rig.set(SpectralFreeze::kFreezeId, 1.0f);
    rig.set(SpectralFreeze::kShiftId, 7.0f);
    for (int i = 0; i < 8; ++i) {
        rig.run();
    }
    state.setFrames(512).setSampleRate(48000.0);
    state.measure([&]() noexcept { rig.run(); });
}
