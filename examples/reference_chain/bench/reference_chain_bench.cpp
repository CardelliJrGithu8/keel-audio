// Whole-chain cost per frame through the processor::Instance (pipeline, lanes, segments included),
// in the three filter modes and with the filter off, plus a gain ramp in flight.

#include <keel/bench/bench.hpp>
#include <keel/examples/reference_chain.hpp>
#include <keel/processor/instance.hpp>
#include <keel/processor/testing/host.hpp>
#include <keel/rt/denormals.hpp>

using namespace keel;
using keel::examples::ReferenceChain;

namespace {

constexpr double kRate = 48000.0;
constexpr base::Frames kFrames = 512;

struct Rig {
    base::NonRealtime nrt;
    processor::HostLink link;
    processor::testing::Host host;

    explicit Rig(float mode) : host(nrt, processor::Instance::create<ReferenceChain>(nrt, link)) {
        static_cast<void>(host.configure(kRate, kFrames, audio::ChannelLayout::stereo()));
        const std::uint32_t modeIndex = ReferenceChain::table().indexOf(ReferenceChain::kModeId).value_or(5);
        host.instance().values().set(modeIndex, mode);
        host.instance().pipeline().flush();
    }
};

void run(bench::State& state, float mode) {
    rt::DenormalGuard denormals;
    Rig rig(mode);
    base::SamplePosition position = 0;
    state.setFrames(kFrames).setSampleRate(kRate);
    state.measure([&]() noexcept {
        static_cast<void>(rig.host.process(kFrames, position));
        position += kFrames;
        bench::doNotOptimize(rig.host.output().data(0)[kFrames - 1]);
    });
}

} // namespace

KEEL_BENCH(reference_chain_filter_off_512) { run(state, 0.0f); }
KEEL_BENCH(reference_chain_lowpass_512) { run(state, 1.0f); }
KEEL_BENCH(reference_chain_bandpass_512) { run(state, 2.0f); }
KEEL_BENCH(reference_chain_highpass_512) { run(state, 3.0f); }
