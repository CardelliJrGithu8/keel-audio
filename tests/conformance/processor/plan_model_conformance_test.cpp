// The processor conformance template (RS-9) instantiated for graph::PlanModel, the model that runs a
// graph: a provider with two input buses (main and sidechain) and two output buses (main and aux),
// so that the template's comparison of every output bus has two to compare.

#include "processor_conformance.hpp"

#include <keel/graph/builtin_nodes.hpp>
#include <keel/graph/patch.hpp>
#include <keel/graph/plan_model.hpp>
#include <keel/params/spec.hpp>
#include <keel/params/table.hpp>

#include <cstdint>

using namespace keel;

namespace {

/// The patch (plan_model.hpp: graph input port i is the spec's input bus i, output port i its output
/// bus i):
///
///   in   -> gain (parameter "level") -> shape, in a 2x oversample group -> latency 24 -> out
///   side -> shape (bypassed at runtime by parameter "side bypass") --\
///   in   ------------------------------------------------------------ sum -> delay 700 -> gain (parameter "aux") -> aux
///   aux gain's output -> feedback of 600 frames -> sum
///
/// The main path reports the group's and the look-ahead's latency, so the compiler aligns the aux
/// output with it and the instance delays its dry path by it; the delay is longer than a block and
/// the feedback edge is aligned to the absolute position (RS-12b).
struct TwoBusProvider {
    static constexpr params::Id kLevelId = params::Id::of("conformance.level");
    static constexpr params::Id kAuxId = params::Id::of("conformance.aux");
    static constexpr params::Id kSideBypassId = params::Id::of("conformance.sideBypass");

    [[nodiscard]] static const params::Table& table() {
        static const params::Table kTable = [] {
            params::Table::Builder builder;
            builder.group("Graph");
            builder.add(params::Spec{.id = kLevelId,
                                     .name = "Level",
                                     .shortName = "Level",
                                     .unit = "",
                                     .mapping = params::Mapping::linear(0.0f, 2.0f),
                                     .defaultPlain = 1.0f,
                                     .smoothing = {params::Smoothing::Linear, 0.01f},
                                     .flags = params::Automatable});
            builder.add(params::Spec{.id = kAuxId,
                                     .name = "Aux",
                                     .shortName = "Aux",
                                     .unit = "",
                                     .mapping = params::Mapping::linear(0.0f, 1.0f),
                                     .defaultPlain = 0.5f,
                                     .smoothing = {params::Smoothing::None, 0.0f},
                                     .flags = params::Automatable});
            builder.add(params::Spec{.id = kSideBypassId,
                                     .name = "Side bypass",
                                     .shortName = "SideByp",
                                     .unit = "",
                                     .mapping = params::Mapping::boolean(),
                                     .defaultPlain = 0.0f,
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
            // Optional, so the template also runs it with the bus deactivated: a compiled plan must
            // run when a host does not activate a sidechain (ADR-0049).
            processor::BusSpec{"side", processor::BusDirection::Input, processor::BusKind::Sidechain,
                               std::span<const audio::ChannelLayout>(kLayouts), true, processor::BusSpec::kNoPair},
            processor::BusSpec{"out", processor::BusDirection::Output, processor::BusKind::Main,
                               std::span<const audio::ChannelLayout>(kLayouts), false, 0},
            processor::BusSpec{"aux", processor::BusDirection::Output, processor::BusKind::Aux,
                               std::span<const audio::ChannelLayout>(kLayouts), false, processor::BusSpec::kNoPair},
        };
        static const processor::Spec kSpec = [] {
            processor::Spec spec;
            spec.id = "org.keel.conformance.two-bus-graph";
            spec.name = "Two-bus graph";
            spec.vendor = "Keel";
            spec.version = processor::Version{1, 0, 0};
            spec.categories = processor::CategoryAudioEffect;
            spec.capabilities = processor::CapabilityLatency;
            spec.buses = std::span<const processor::BusSpec>(kBuses);
            spec.parameters = &table();
            spec.stateSchema = state::Schema{"two-bus-graph", 1};
            spec.controlInterval = 32;
            return spec;
        }();
        return kSpec;
    }

    [[nodiscard]] static graph::Patch patch(const processor::Configure& configure) {
        using graph::PortRef;
        const auto channels = [&](std::size_t bus) {
            return bus < configure.buses.size() ? configure.buses[bus].layout.channelCount() : 2u;
        };
        graph::Patch patch;
        patch.addInput("in", channels(0));
        patch.addInput("side", channels(1));
        patch.addOutput("out", channels(2));
        patch.addOutput("aux", channels(3));
        const params::Table& parameters = table();
        graph::NodeConfig levelConfig;
        levelConfig.params["gain"] = parameters.indexOf(kLevelId).value_or(0);
        const std::uint32_t level = patch.addNode(1, "gain", "level", levelConfig);
        graph::NodeConfig driveConfig;
        driveConfig.values["drive"] = 2.5;
        const std::uint32_t shape = patch.addNode(2, "shape", "shape", driveConfig);
        graph::NodeConfig lookConfig;
        lookConfig.values["frames"] = 24;
        const std::uint32_t look = patch.addNode(3, "latency", "look", lookConfig);
        graph::NodeConfig sideConfig;
        sideConfig.values["drive"] = 3.0;
        const std::uint32_t side = patch.addNode(4, "shape", "side", sideConfig);
        patch.nodes[side].bypassParam = parameters.indexOf(kSideBypassId).value_or(2);
        graph::NodeConfig sumConfig;
        sumConfig.values["inputs"] = 3;
        const std::uint32_t sum = patch.addNode(5, "sum", "sum", sumConfig);
        graph::NodeConfig delayConfig;
        delayConfig.values["frames"] = 700;
        const std::uint32_t delay = patch.addNode(6, "delay", "delay", delayConfig);
        graph::NodeConfig auxConfig;
        auxConfig.params["gain"] = parameters.indexOf(kAuxId).value_or(1);
        const std::uint32_t aux = patch.addNode(7, "gain", "aux", auxConfig);
        patch.connect(PortRef::graphInput(0), PortRef::of(level, 0));
        patch.connect(PortRef::of(level, 0), PortRef::of(shape, 0));
        patch.connect(PortRef::of(shape, 0), PortRef::of(look, 0));
        patch.connect(PortRef::of(look, 0), PortRef::graphOutput(0));
        patch.connect(PortRef::graphInput(1), PortRef::of(side, 0));
        patch.connect(PortRef::of(side, 0), PortRef::of(sum, 0));
        patch.connect(PortRef::graphInput(0), PortRef::of(sum, 1));
        patch.connectFeedback(PortRef::of(aux, 0), PortRef::of(sum, 2), 600);
        patch.connect(PortRef::of(sum, 0), PortRef::of(delay, 0));
        patch.connect(PortRef::of(delay, 0), PortRef::of(aux, 0));
        patch.connect(PortRef::of(aux, 0), PortRef::graphOutput(1));
        patch.addGroup(100, 2, {shape});
        return patch;
    }

    static void registerNodes(graph::NodeRegistry& registry) { graph::registerBuiltinNodes(registry); }
};

using TwoBusGraph = graph::PlanModel<TwoBusProvider>;

/// A graph effect of its inputs: PlanModel reads no events. The level (smoothed) and the aux gain
/// move between control ticks, the side shape is bypassed at runtime and back, and the framework
/// bypass crossfades the main bus while the aux bus keeps the graph's output.
conformance::Script twoBusScript() {
    const params::Table& table = TwoBusProvider::table();
    const std::uint32_t level = table.indexOf(TwoBusProvider::kLevelId).value_or(0);
    const std::uint32_t aux = table.indexOf(TwoBusProvider::kAuxId).value_or(1);
    const std::uint32_t sideBypass = table.indexOf(TwoBusProvider::kSideBypassId).value_or(2);
    conformance::Script script;
    script.name = "graph::PlanModel (two input and two output buses)";
    script.automation = {{1000, level, 1.5f}, {2500, aux, 0.9f},      {4000, sideBypass, 1.0f},
                         {5003, level, 0.4f}, {6000, sideBypass, 0.0f}, {7001, aux, 0.2f}};
    script.bypassToggles = {3000, 3600};
    script.total = 8192;
    script.start = 5;
    // Liveness (check 7): the plan's own level, which is a gain on the main bus. No floor against
    // bypass is declared because bypass here is the framework's dry path around a graph, and what
    // the graph does to the level at unity is the plan's business rather than this template's.
    script.liveness.control = level;
    script.liveness.sweepPlain = {0.25f, 0.5f, 1.0f, 1.5f};
    script.movingControls.gate = true; // check 9: the framework's own models gate it
    return script;
}

} // namespace

KEEL_TEST(conformance_processor_graph_plan_model) {
    const base::NonRealtime nrt;
    processor::HostLink link;
    conformance::runProcessorConformance(
        ctx, nrt, [&]() { return processor::Instance::create<TwoBusGraph>(nrt, link, nrt); }, twoBusScript());
}
