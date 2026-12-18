// The graph-node conformance template (RS-9) instantiated for every built-in node kind of
// keel/graph (registerBuiltinNodes) and for oversample groups around a nonlinear and a stateful kind.

#include "node_conformance.hpp"

#include <keel/graph/builtin_nodes.hpp>
#include <keel/graph/node.hpp>

#include <cstdint>

using namespace keel;
using conformance::NodeRun;
using conformance::NodeUnderTest;

namespace {

graph::NodeConfig valueConfig(const char* name, double value) {
    graph::NodeConfig config;
    config.values[name] = value;
    return config;
}

graph::NodeConfig gainConfig(std::uint32_t copy, std::uint32_t stage) {
    return valueConfig("gain", 0.5 + 0.1 * copy + 0.05 * stage);
}

// Copy 3's first stage delays by 90 frames, more than the 64-frame maximum block.
graph::NodeConfig delayConfig(std::uint32_t copy, std::uint32_t stage) {
    return valueConfig("frames", 3.0 + 29.0 * copy + stage);
}

// Every chain reports a different latency, so the compiler aligns the graph outputs with
// compensation lines, whose state a plan swap must carry too.
graph::NodeConfig latencyConfig(std::uint32_t copy, std::uint32_t) {
    return valueConfig("frames", 5.0 + 40.0 * copy);
}

graph::NodeConfig sumConfig(std::uint32_t, std::uint32_t) {
    return valueConfig("inputs", 3.0);
}

graph::NodeConfig shapeConfig(std::uint32_t copy, std::uint32_t stage) {
    return valueConfig("drive", 1.5 + copy + 0.5 * stage);
}

graph::NodeConfig groupDelayConfig(std::uint32_t copy, std::uint32_t) {
    return valueConfig("frames", 7.0 + 11.0 * copy);
}

} // namespace

// Built-in kinds. Each claims state continuity: the graph documents that signal state survives a
// swap that keeps a node's identity (ADR-0008, RS-16); for kinds without state it is trivially true.

KEEL_TEST(conformance_graph_gain_node_conforms_with_values_and_with_a_parameter_lane) {
    NodeUnderTest node;
    node.kind = "gain";
    node.label = "gain (4 chains of 2)";
    node.config = &gainConfig;
    node.stages = 2;
    conformance::runNodeConformance(ctx, node);
    NodeUnderTest laned;
    laned.kind = "gain";
    laned.label = "gain bound to a per-frame parameter lane";
    laned.laneParameter = "gain";
    conformance::runNodeConformance(ctx, laned);
}

KEEL_TEST(conformance_graph_delay_node_conforms_across_blocks_longer_than_the_maximum) {
    NodeUnderTest node;
    node.kind = "delay";
    node.label = "delay (4 chains of 2, up to 90 frames)";
    node.config = &delayConfig;
    node.stages = 2;
    conformance::runNodeConformance(ctx, node);
}

KEEL_TEST(conformance_graph_latency_node_conforms_with_compensated_outputs) {
    NodeUnderTest node;
    node.kind = "latency";
    node.label = "latency (5, 45, 85 and 125 frames, outputs aligned)";
    node.config = &latencyConfig;
    conformance::runNodeConformance(ctx, node);
}

KEEL_TEST(conformance_graph_meter_node_conforms_as_a_pass_through) {
    NodeUnderTest node;
    node.kind = "meter";
    node.label = "meter (4 chains of 2)";
    node.stages = 2;
    conformance::runNodeConformance(ctx, node);
}

KEEL_TEST(conformance_graph_sum_node_conforms_with_three_inputs) {
    NodeUnderTest node;
    node.kind = "sum";
    node.label = "sum (3 inputs)";
    node.config = &sumConfig;
    conformance::runNodeConformance(ctx, node);
}

KEEL_TEST(conformance_graph_pass_node_conforms) {
    NodeUnderTest node;
    node.kind = "pass";
    node.label = "pass (4 chains of 2)";
    node.stages = 2;
    conformance::runNodeConformance(ctx, node);
}

KEEL_TEST(conformance_graph_shape_node_conforms) {
    NodeUnderTest node;
    node.kind = "shape";
    node.label = "shape (4 chains of 2)";
    node.config = &shapeConfig;
    node.stages = 2;
    conformance::runNodeConformance(ctx, node);
}

// Oversample groups: each chain inside a group of its own. The group's resampler state is keyed by
// the group identity and the inner nodes keep theirs (oversample_group.hpp).

KEEL_TEST(conformance_graph_oversample_groups_conform_around_shape_and_delay) {
    NodeUnderTest shaped;
    shaped.kind = "shape";
    shaped.label = "shape x2 in 4x groups (31 taps)";
    shaped.config = &shapeConfig;
    shaped.stages = 2;
    shaped.oversample = 4;
    shaped.groupTaps = 31;
    conformance::runNodeConformance(ctx, shaped);
    NodeUnderTest delayed;
    delayed.kind = "delay";
    delayed.label = "delay in 2x groups (default taps)";
    delayed.config = &groupDelayConfig;
    delayed.oversample = 2;
    conformance::runNodeConformance(ctx, delayed);
}
