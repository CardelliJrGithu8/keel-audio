// A graph product through processor::Instance: buses mapped to graph ports, a node bound to a
// parameter of the product's table, latency reported through the instance, a patch edit while
// running (state carried across the swap), and realtime safety under the guard.

#include <keel/graph/builtin_nodes.hpp>
#include <keel/graph/plan_model.hpp>
#include <keel/params/spec.hpp>
#include <keel/params/table.hpp>
#include <keel/processor/instance.hpp>
#include <keel/processor/testing/gain_model.hpp>
#include <keel/processor/testing/host.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <cstdio>
#include <vector>

using namespace keel;
using namespace keel::graph;

namespace {

constexpr double kRate = 48000.0;
constexpr Frames kMax = 64;

struct ChainProvider {
    static constexpr params::Id kGainId = params::Id::of("chain.gain");
    static constexpr NodeIdentity kGainNode = 1;
    static constexpr NodeIdentity kLookNode = 2;
    static constexpr Frames kLookAhead = 7;

    [[nodiscard]] static const params::Table& table() {
        static const params::Table kTable = [] {
            params::Table::Builder builder;
            builder.group("Chain");
            builder.add(params::Spec{.id = kGainId,
                                     .name = "Gain",
                                     .shortName = "Gain",
                                     .unit = "",
                                     .mapping = params::Mapping::linear(0.0f, 2.0f),
                                     .defaultPlain = 1.0f,
                                     .smoothing = {params::Smoothing::None, 0.0f},
                                     .flags = params::Automatable});
            return builder.build();
        }();
        return kTable;
    }

    [[nodiscard]] static const processor::Spec& spec() {
        static constexpr audio::ChannelLayout kLayouts[] = {audio::ChannelLayout::stereo(), audio::ChannelLayout::mono()};
        static constexpr processor::BusSpec kBuses[] = {
            processor::BusSpec{"in", processor::BusDirection::Input, processor::BusKind::Main,
                               std::span<const audio::ChannelLayout>(kLayouts), false, processor::BusSpec::kNoPair},
            processor::BusSpec{"out", processor::BusDirection::Output, processor::BusKind::Main,
                               std::span<const audio::ChannelLayout>(kLayouts), false, 0},
        };
        static const processor::Spec kSpec = [] {
            processor::Spec spec;
            spec.id = "org.keel.test.graph-chain";
            spec.name = "Graph Chain";
            spec.vendor = "Keel";
            spec.version = processor::Version{1, 0, 0};
            spec.categories = processor::CategoryAudioEffect;
            spec.capabilities = processor::CapabilityLatency;
            spec.buses = std::span<const processor::BusSpec>(kBuses);
            spec.parameters = &table();
            spec.stateSchema = state::Schema{"graph-chain", 1};
            spec.controlInterval = 32;
            return spec;
        }();
        return kSpec;
    }

    [[nodiscard]] static Patch patch(const processor::Configure& configure) {
        const std::uint32_t channels = configure.buses.empty() ? 2u : configure.buses[0].layout.channelCount();
        Patch patch;
        patch.addInput("in", channels);
        patch.addOutput("out", channels);
        NodeConfig gainConfig;
        gainConfig.params["gain"] = table().indexOf(kGainId).value_or(0);
        const std::uint32_t gain = patch.addNode(kGainNode, "gain", "gain", gainConfig);
        NodeConfig lookConfig;
        lookConfig.values["frames"] = kLookAhead;
        const std::uint32_t look = patch.addNode(kLookNode, "latency", "look", lookConfig);
        patch.connect(PortRef::graphInput(0), PortRef::of(gain, 0));
        patch.connect(PortRef::of(gain, 0), PortRef::of(look, 0));
        patch.connect(PortRef::of(look, 0), PortRef::graphOutput(0));
        return patch;
    }

    static void registerNodes(NodeRegistry& registry) { registerBuiltinNodes(registry); }
};

using ChainModel = PlanModel<ChainProvider>;

static_assert(processor::Model<ChainModel>);

float ramp(base::SamplePosition position) { return 0.001f * static_cast<float>(position); }

/// Runs `total` frames in cut-up blocks under a realtime probe (the test thread counts as the
/// audio thread for its duration, so nothing here may allocate) and collects channel 0 of the
/// output into `collected`, which the caller reserved. Returns the guard violations seen.
std::uint32_t run(processor::testing::Host& host, std::int64_t total, base::SamplePosition start, std::vector<float>& collected) {
    static const Frames kCut[] = {1, 7, 64, 13, 50, 2, 33};
    collected.clear();
    KEEL_ASSERT(collected.capacity() >= static_cast<std::size_t>(total));
    keel::testing::RealtimeProbe::reset();
    keel::testing::RealtimeProbe probe;
    base::SamplePosition position = start;
    std::size_t index = 0;
    std::int64_t remaining = total;
    while (remaining > 0) {
        Frames frames = kCut[index++ % 7];
        if (static_cast<std::int64_t>(frames) > remaining) {
            frames = static_cast<Frames>(remaining);
        }
        audio::View<float> in = host.input();
        for (std::uint32_t c = 0; c < in.numChannels(); ++c) {
            for (Frames f = 0; f < frames; ++f) {
                in.data(c)[f] = ramp(position + static_cast<base::SamplePosition>(f)) * static_cast<float>(c + 1);
            }
        }
        const processor::ProcessStatus status = host.process(frames, position);
        KEEL_ASSERT(status == processor::ProcessStatus::Continue);
        static_cast<void>(status);
        for (Frames f = 0; f < frames; ++f) {
            collected.push_back(host.output().data(0)[f]); // within the reserved capacity: no allocation
        }
        position += frames;
        remaining -= frames;
    }
    return keel::testing::RealtimeProbe::violations();
}

} // namespace

KEEL_TEST(graph_plan_model_runs_a_graph_through_the_instance) {
    base::NonRealtime nrt;
    processor::HostLink link;
    processor::testing::Host host(nrt, processor::Instance::create<ChainModel>(nrt, link, nrt));
    KEEL_REQUIRE(host.configure(kRate, kMax, audio::ChannelLayout::stereo()).ok());
    KEEL_CHECK_EQ(host.instance().latency(), ChainProvider::kLookAhead);

    ChainModel* model = host.instance().modelAs<ChainModel>();
    KEEL_REQUIRE(model != nullptr);
    KEEL_CHECK(host.instance().modelAs<processor::testing::GainModel>() == nullptr);
    std::printf("%s", model->runtime().describeActive().c_str());

    std::vector<float> collected;
    collected.reserve(1000);
    KEEL_CHECK_EQ(run(host, 300, 0, collected), 0u);
    KEEL_CHECK_EQ(collected[3], 0.0f);                       // inside the look-ahead
    KEEL_CHECK_NEAR(collected[107], ramp(100), 1e-6f);       // delayed by 7, gain 1
    KEEL_CHECK_NEAR(host.output().data(1)[0], host.output().data(0)[0] * 2.0f, 1e-6f); // channel 1 carries twice the ramp

    // The gain node reads the product's parameter lane.
    const std::uint32_t gainIndex = host.instance().parameters().indexOf(ChainProvider::kGainId).value_or(0);
    host.instance().values().set(gainIndex, 0.5f);
    host.instance().pipeline().flush();
    KEEL_CHECK_EQ(run(host, 300, 300, collected), 0u);
    KEEL_CHECK_NEAR(collected[107], 0.5f * ramp(400), 1e-6f);

    // A patch edit while running: a zero-length delay is inserted after the gain (a pure
    // pass-through, so the stream should not change); the look-ahead's memory is carried over.
    Patch edited = model->runtime().patch();
    NodeConfig delayConfig;
    delayConfig.values["frames"] = 0;
    const std::uint32_t delay = edited.addNode(3, "delay", "d", delayConfig);
    edited.connections.clear();
    edited.connect(PortRef::graphInput(0), PortRef::of(0, 0));
    edited.connect(PortRef::of(0, 0), PortRef::of(delay, 0));
    edited.connect(PortRef::of(delay, 0), PortRef::of(1, 0));
    edited.connect(PortRef::of(1, 0), PortRef::graphOutput(0));
    KEEL_REQUIRE(model->runtime().setPatch(edited, model->registry()).ok());
    KEEL_CHECK_EQ(run(host, 300, 600, collected), 0u); // the adoption happens inside this run
    KEEL_CHECK_EQ(model->runtime().swap().adoptions(), 2u);
    KEEL_CHECK_EQ(model->runtime().swap().stateAdoptions(), 1u); // the look-ahead
    KEEL_CHECK_NEAR(collected[0], 0.5f * ramp(593), 1e-6f);      // frame 600 carries input 593 from the old plan's memory
    KEEL_CHECK_NEAR(collected[107], 0.5f * ramp(700), 1e-6f);
    KEEL_CHECK_EQ(model->runtime().reclaim(), 1u);

    // Reset clears the look-ahead memory.
    host.instance().reset();
    KEEL_CHECK_EQ(run(host, 20, 900, collected), 0u);
    KEEL_CHECK_EQ(collected[3], 0.0f);
    host.instance().deactivate();
}

KEEL_TEST(graph_plan_model_reports_compile_failures_from_configure) {
    struct BadProvider : ChainProvider {
        [[nodiscard]] static Patch patch(const processor::Configure&) {
            Patch patch;
            patch.addInput("in", 2);
            patch.addOutput("out", 2);
            patch.addNode(1, "no-such-kind");
            return patch;
        }
    };
    base::NonRealtime nrt;
    processor::HostLink link;
    processor::testing::Host host(nrt, processor::Instance::create<PlanModel<BadProvider>>(nrt, link, nrt));
    KEEL_CHECK_FALSE(host.configure(kRate, kMax, audio::ChannelLayout::stereo()).ok());
    auto* model = host.instance().modelAs<PlanModel<BadProvider>>();
    KEEL_REQUIRE(model != nullptr);
    KEEL_CHECK_FALSE(model->runtime().diagnostics().empty());
}
