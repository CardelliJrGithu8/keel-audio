// The sidechain contract (docs/adr/0049-sidechain-inputs.md): what a model reads when a host
// deactivates an input, hands over fewer channels than the layout, leaves a channel pointer null or
// omits the bus altogether, and which bus lists the plug-in formats can express at all.

#include <keel/base/rt_guard.hpp>
#include <keel/processor/instance.hpp>
#include <keel/processor/testing/sidechain_model.hpp>
#include <keel/rt/scope.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <cmath>
#include <limits>
#include <memory>
#include <span>
#include <vector>

using namespace keel;
using namespace keel::processor;
using keel::base::NonRealtime;
using keel::processor::testing::SidechainModel;

namespace {

constexpr double kRate = 48000.0;
constexpr Frames kMax = 128;
constexpr audio::ChannelLayout kStereo = audio::ChannelLayout::stereo();

/// A host that misbehaves exactly as the formats allow it to. Every knob below is something CLAP or
/// VST3 lets a real host do to an input bus, and the model must see the contract regardless.
struct Rig {
    Rig(const NonRealtime& nrt, bool sidechainActive, audio::ChannelLayout layout = kStereo)
        : instance(Instance::create<SidechainModel>(nrt, nullHostLink())),
          context(nrt, rt::RealtimeThreadContext::Config{}), mainBuffer(nrt, layout.channelCount(), kMax),
          sideBuffer(nrt, layout.channelCount(), kMax), outBuffer(nrt, layout.channelCount(), kMax),
          sideChannels(layout.channelCount(), nullptr), busLayout(layout) {
        const BusConfig configs[3] = {BusConfig{layout, true}, BusConfig{layout, sidechainActive},
                                      BusConfig{layout, true}};
        Configure configure;
        configure.sampleRate = kRate;
        configure.maxFrames = kMax;
        configure.buses = std::span<const BusConfig>(configs, 3);
        configure.nrt = &nrt;
        configured = instance->configure(configure).ok() && instance->activate().ok();
    }

    /// How the host presents the sidechain this block.
    std::uint32_t suppliedChannels = 2; ///< clamped to the layout below
    int nullChannel = -1;               ///< this channel's pointer is null (CLAP and VST3 both allow it)
    ConstantMask suppliedMask = 0;      ///< the host's silence hint for the channels it supplies
    bool omitBus = false;               ///< the host hands over the main input only

    [[nodiscard]] ProcessStatus process(Frames frames) noexcept {
        const std::uint32_t channels = busLayout.channelCount();
        const std::uint32_t supplied = suppliedChannels < channels ? suppliedChannels : channels;
        for (std::uint32_t c = 0; c < supplied; ++c) {
            sideChannels[c] = static_cast<int>(c) == nullChannel ? nullptr : sideBuffer.view().data(c);
        }
        InputBus buses[2];
        buses[0].audio = mainBuffer.view().slice(0, frames);
        buses[0].layout = busLayout;
        buses[0].active = true;
        buses[1].audio = audio::View<const float>(sideChannels.data(), supplied, frames);
        buses[1].constantMask = suppliedMask;
        buses[1].layout = busLayout;
        buses[1].active = true; // what the adapter believed; the instance takes activation from the configure
        OutputBus outputs[1];
        outputs[0].audio = outBuffer.view().slice(0, frames);
        outputs[0].layout = busLayout;
        outputs[0].active = true;

        rt::RealtimeScope scope(context);
        Block block;
        block.inputs = std::span<const InputBus>(buses, omitBus ? 1u : 2u);
        block.outputs = std::span<OutputBus>(outputs, 1);
        block.frames = frames;
        block.position = position;
        block.flags = FlagSteadyTime;
        block.rt = &scope.token();
        const ProcessStatus status = instance->process(block);
        position += frames;
        return status;
    }

    [[nodiscard]] const SidechainModel::Seen& seen() noexcept { return instance->modelAs<SidechainModel>()->seen(); }

    std::unique_ptr<Instance> instance;
    rt::RealtimeThreadContext context;
    audio::Buffer<float> mainBuffer;
    audio::Buffer<float> sideBuffer;
    audio::Buffer<float> outBuffer;
    std::vector<const float*> sideChannels;
    audio::ChannelLayout busLayout;
    base::SamplePosition position = 0;
    bool configured = false;
};

void fill(audio::View<float> view, float value) noexcept {
    for (std::uint32_t c = 0; c < view.numChannels(); ++c) {
        for (std::uint32_t f = 0; f < view.numFrames(); ++f) {
            view.at(c, f) = value + static_cast<float>(c);
        }
    }
}

constexpr audio::ChannelLayout kLayouts[] = {audio::ChannelLayout::stereo(), audio::ChannelLayout::mono()};
constexpr std::span<const audio::ChannelLayout> kAny{kLayouts};

} // namespace

KEEL_TEST(processor_spec_rejects_bus_lists_the_formats_cannot_express) {
    const Spec& valid = SidechainModel::spec();
    KEEL_CHECK(isValid(valid));

    // A main bus that is not the first of its direction: CLAP's main-port flag and VST3's bus index
    // zero both mean "first", so the mapping would be a lie.
    static constexpr BusSpec kMainSecond[] = {
        BusSpec{"sidechain", BusDirection::Input, BusKind::Sidechain, kAny, true, BusSpec::kNoPair},
        BusSpec{"in", BusDirection::Input, BusKind::Main, kAny, false, BusSpec::kNoPair},
        BusSpec{"out", BusDirection::Output, BusKind::Main, kAny, false, BusSpec::kNoPair},
    };
    Spec broken = valid;
    broken.buses = std::span<const BusSpec>(kMainSecond);
    KEEL_CHECK_FALSE(isValid(broken));

    static constexpr BusSpec kTwoMains[] = {
        BusSpec{"in", BusDirection::Input, BusKind::Main, kAny, false, BusSpec::kNoPair},
        BusSpec{"in 2", BusDirection::Input, BusKind::Main, kAny, false, BusSpec::kNoPair},
        BusSpec{"out", BusDirection::Output, BusKind::Main, kAny, false, BusSpec::kNoPair},
    };
    broken = valid;
    broken.buses = std::span<const BusSpec>(kTwoMains);
    KEEL_CHECK_FALSE(isValid(broken));

    static constexpr BusSpec kSidechainOut[] = {
        BusSpec{"in", BusDirection::Input, BusKind::Main, kAny, false, BusSpec::kNoPair},
        BusSpec{"out", BusDirection::Output, BusKind::Main, kAny, false, BusSpec::kNoPair},
        BusSpec{"side out", BusDirection::Output, BusKind::Sidechain, kAny, true, BusSpec::kNoPair},
    };
    broken = valid;
    broken.buses = std::span<const BusSpec>(kSidechainOut);
    KEEL_CHECK_FALSE(isValid(broken));

    static constexpr BusSpec kOptionalMain[] = {
        BusSpec{"in", BusDirection::Input, BusKind::Main, kAny, true, BusSpec::kNoPair},
        BusSpec{"out", BusDirection::Output, BusKind::Main, kAny, false, BusSpec::kNoPair},
    };
    broken = valid;
    broken.buses = std::span<const BusSpec>(kOptionalMain);
    KEEL_CHECK_FALSE(isValid(broken));

    // An optional aux input beside a main one stays valid: that is the shape being enabled.
    static constexpr BusSpec kMainThenAux[] = {
        BusSpec{"in", BusDirection::Input, BusKind::Main, kAny, false, BusSpec::kNoPair},
        BusSpec{"aux", BusDirection::Input, BusKind::Aux, kAny, true, BusSpec::kNoPair},
        BusSpec{"out", BusDirection::Output, BusKind::Main, kAny, false, BusSpec::kNoPair},
    };
    broken = valid;
    broken.buses = std::span<const BusSpec>(kMainThenAux);
    KEEL_CHECK(isValid(broken));
}

KEEL_TEST(processor_deactivated_sidechain_reads_as_silence_at_its_configured_width) {
    const NonRealtime nrt;
    Rig rig(nrt, false);
    KEEL_REQUIRE(rig.configured);
    fill(rig.mainBuffer.view(), 0.25f);
    fill(rig.sideBuffer.view(), 1.0f); // a host that keeps feeding a bus it deactivated

    KEEL_CHECK(rig.process(64) == ProcessStatus::Continue);
    const SidechainModel::Seen seen = rig.seen();
    KEEL_CHECK_FALSE(seen.active);                         // the configure's activation, not the block's
    KEEL_CHECK_EQ(seen.channels, 2u);                      // never an empty view (rule 2)
    KEEL_CHECK(seen.constantMask == allConstant(2));
    KEEL_CHECK_EQ(seen.absoluteSum, 0.0f);                 // silence, although the host supplied audio
    KEEL_CHECK_EQ(rig.outBuffer.view().at(0, 7), 0.25f);   // the main path is untouched
    KEEL_CHECK_EQ(rig.outBuffer.view().at(1, 7), 1.25f);

    // The same holds when the host omits the bus, which is what an adapter does for a port a host
    // never passes.
    rig.omitBus = true;
    KEEL_CHECK(rig.process(64) == ProcessStatus::Continue);
    KEEL_CHECK_EQ(rig.seen().channels, 2u);
    KEEL_CHECK_EQ(rig.seen().absoluteSum, 0.0f);
}

KEEL_TEST(processor_missing_channels_and_null_pointers_read_as_silence) {
    const NonRealtime nrt;
    Rig rig(nrt, true);
    KEEL_REQUIRE(rig.configured);
    fill(rig.mainBuffer.view(), 0.0f);
    fill(rig.sideBuffer.view(), 1.0f); // channel 0 holds 1.0, channel 1 holds 2.0

    // Everything supplied: the sidechain reaches the model and its mask stays the host's.
    KEEL_CHECK(rig.process(32) == ProcessStatus::Continue);
    SidechainModel::Seen seen = rig.seen();
    KEEL_CHECK(seen.active);
    KEEL_CHECK_EQ(seen.channels, 2u);
    KEEL_CHECK(seen.constantMask == ConstantMask{0});
    KEEL_CHECK_EQ(seen.firstSample, 1.0f);
    // fill() offsets each channel by its index: main channel 1 holds 1.0, the sidechain's holds 2.0.
    KEEL_CHECK_EQ(rig.outBuffer.view().at(1, 3), 3.0f);

    // One channel of two: the missing channel is silence, and only its bit is set.
    rig.suppliedChannels = 1;
    KEEL_CHECK(rig.process(32) == ProcessStatus::Continue);
    seen = rig.seen();
    KEEL_CHECK_EQ(seen.channels, 2u);
    KEEL_CHECK(seen.constantMask == markConstant(0, 1));
    KEEL_CHECK_EQ(rig.outBuffer.view().at(0, 3), 1.0f); // 0.0 (main) + 1.0 (sidechain channel 0)
    KEEL_CHECK_EQ(rig.outBuffer.view().at(1, 3), 1.0f); // 1.0 (main) + silence

    // Two channels, one of them a null pointer: the same silence, without reading through it.
    rig.suppliedChannels = 2;
    rig.nullChannel = 0;
    KEEL_CHECK(rig.process(32) == ProcessStatus::Continue);
    seen = rig.seen();
    KEEL_CHECK(seen.constantMask == markConstant(0, 0));
    KEEL_CHECK_EQ(seen.firstSample, 0.0f);
    KEEL_CHECK_EQ(rig.outBuffer.view().at(1, 3), 3.0f); // the channel that was supplied still arrives

    // A host's own silence hint for a channel it did supply is passed through (CLAP calls it a hint).
    rig.nullChannel = -1;
    rig.suppliedMask = markConstant(0, 1);
    KEEL_CHECK(rig.process(32) == ProcessStatus::Continue);
    KEEL_CHECK(rig.seen().constantMask == markConstant(0, 1));
    KEEL_CHECK_EQ(rig.outBuffer.view().at(1, 3), 3.0f); // a hint, not a promise: the samples still count
}

KEEL_TEST(processor_sidechain_survives_non_finite_samples) {
    const NonRealtime nrt;
    Rig rig(nrt, true);
    KEEL_REQUIRE(rig.configured);
    fill(rig.mainBuffer.view(), 0.0f);
    fill(rig.sideBuffer.view(), 1.0f);
    rig.sideBuffer.view().at(0, 5) = std::numeric_limits<float>::quiet_NaN();
    rig.sideBuffer.view().at(1, 6) = std::numeric_limits<float>::infinity();

    KEEL_CHECK(rig.process(32) == ProcessStatus::Continue);
    KEEL_CHECK_EQ(rig.seen().nonFinite, 2u);
    for (std::uint32_t c = 0; c < 2; ++c) {
        for (Frames f = 0; f < 32; ++f) {
            KEEL_REQUIRE(std::isfinite(rig.outBuffer.view().at(c, f)));
        }
    }

    // Nothing is left behind: a clean block afterwards reads exactly as it should.
    fill(rig.sideBuffer.view(), 1.0f);
    KEEL_CHECK(rig.process(32) == ProcessStatus::Continue);
    KEEL_CHECK_EQ(rig.seen().nonFinite, 0u);
    KEEL_CHECK_EQ(rig.outBuffer.view().at(0, 5), 1.0f);
}

KEEL_TEST(processor_input_normalisation_is_realtime_safe) {
    if (!base::guard::isCompiledIn()) {
        KEEL_SKIP("allocation guard is compiled into Guarded test executables only");
    }
    const NonRealtime nrt;
    Rig rig(nrt, false);
    KEEL_REQUIRE(rig.configured);
    fill(rig.mainBuffer.view(), 0.5f);

    const std::uint64_t allocationsBefore = base::guard::allocationCount();
    std::uint32_t violations = 0;
    {
        keel::testing::RealtimeProbe probe;
        for (int block = 0; block < 4; ++block) {
            rig.suppliedChannels = block % 2 == 0 ? 1u : 2u;
            rig.nullChannel = block == 3 ? 1 : -1;
            static_cast<void>(rig.process(64));
        }
        violations = probe.violations();
    }
    KEEL_CHECK_EQ(violations, 0u);
    KEEL_CHECK_EQ(base::guard::allocationCount(), allocationsBefore);
}
