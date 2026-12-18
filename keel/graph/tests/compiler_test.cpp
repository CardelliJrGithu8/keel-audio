// Compiler: validation diagnostics, channel resolution, cycle detection, buffer assignment by
// liveness with in-place reuse, latency propagation, and the plan description.

#include "test_nodes.hpp"

#include <keel/testing/test.hpp>

#include <cstdio>
#include <string>

using namespace keel;
using namespace keel::graph;
using namespace keel::graph::testing;

namespace {

bool mentions(const CompileResult& result, const char* text) {
    for (const std::string& line : result.diagnostics) {
        if (line.find(text) != std::string::npos) {
            return true;
        }
    }
    std::printf("diagnostics did not mention '%s':\n", text);
    for (const std::string& line : result.diagnostics) {
        std::printf("  %s\n", line.c_str());
    }
    return false;
}

} // namespace

KEEL_TEST(graph_compiler_reports_every_validation_error) {
    const base::NonRealtime nrt;
    const NodeRegistry registry = testRegistry();
    const Setup setup = setupFor(nrt, 64);

    {
        Patch patch;
        patch.addInput("in", 2);
        patch.addOutput("out", 2);
        patch.addNode(1, "no-such-kind");
        const CompileResult result = compile(patch, registry, setup);
        KEEL_CHECK_FALSE(result.ok());
        KEEL_CHECK(mentions(result, "unknown node kind"));
    }
    {
        Patch patch;
        patch.addInput("in", 2);
        patch.addOutput("out", 2);
        const std::uint32_t gain = patch.addNode(1, "gain");
        patch.connect(PortRef::graphInput(3), PortRef::of(gain, 0));  // no such input
        patch.connect(PortRef::of(gain, 0), PortRef::graphOutput(5)); // no such output
        patch.connect(PortRef::of(gain, 4), PortRef::of(gain, 0));    // no such port
        patch.connect(PortRef::graphOutput(0), PortRef::of(gain, 0)); // output as a source
        patch.connectFeedback(PortRef::graphInput(0), PortRef::of(gain, 0)); // feedback from a graph input
        const CompileResult result = compile(patch, registry, setup);
        KEEL_CHECK_FALSE(result.ok());
        KEEL_CHECK(mentions(result, "graph input 3 does not exist"));
        KEEL_CHECK(mentions(result, "graph output 5 does not exist"));
        KEEL_CHECK(mentions(result, "has no output port 4"));
        KEEL_CHECK(mentions(result, "cannot be a source"));
        KEEL_CHECK(mentions(result, "feedback connections join two nodes"));
    }
    {
        Patch patch;
        patch.addOutput("out", 2);
        const std::uint32_t a = patch.addNode(1, "gain", "a");
        const std::uint32_t b = patch.addNode(2, "gain", "b");
        patch.connect(PortRef::of(a, 0), PortRef::of(b, 0));
        patch.connect(PortRef::of(b, 0), PortRef::of(a, 0));
        patch.connect(PortRef::of(b, 0), PortRef::graphOutput(0));
        const CompileResult result = compile(patch, registry, setup);
        KEEL_CHECK_FALSE(result.ok());
        KEEL_CHECK(mentions(result, "cycle through"));
        KEEL_CHECK(mentions(result, "without a feedback connection"));
    }
    {
        Patch patch;
        patch.addInput("in", 2);
        patch.addOutput("out", 2);
        const std::uint32_t mono = patch.addNode(1, "const", "mono", valueConfig("channels", 1));
        const std::uint32_t gain = patch.addNode(2, "gain");
        patch.connect(PortRef::graphInput(0), PortRef::of(gain, 0));
        patch.connect(PortRef::of(mono, 0), PortRef::of(gain, 0)); // 1 channel meets 2
        patch.connect(PortRef::of(gain, 0), PortRef::graphOutput(0));
        const CompileResult result = compile(patch, registry, setup);
        KEEL_CHECK_FALSE(result.ok());
        KEEL_CHECK(mentions(result, "producers disagree on the channel count"));
    }
    {
        Patch patch;
        patch.addOutput("out", 2);
        const std::uint32_t gain = patch.addNode(1, "gain"); // unconnected input, undeclared shape
        patch.connect(PortRef::of(gain, 0), PortRef::graphOutput(0));
        const CompileResult result = compile(patch, registry, setup);
        KEEL_CHECK_FALSE(result.ok());
        KEEL_CHECK(mentions(result, "could not be resolved"));
    }
    {
        Patch patch;
        patch.addOutput("out", 2);
        const std::uint32_t mono = patch.addNode(1, "const", "mono", valueConfig("channels", 1));
        patch.connect(PortRef::of(mono, 0), PortRef::graphOutput(0));
        const CompileResult result = compile(patch, registry, setup);
        KEEL_CHECK_FALSE(result.ok());
        KEEL_CHECK(mentions(result, "has 2 channels but connection 0 carries 1"));
    }
    {
        Patch patch;
        patch.addOutput("out", 2);
        patch.addNode(7, "const", "a");
        patch.addNode(7, "const", "b");
        const CompileResult result = compile(patch, registry, setup);
        KEEL_CHECK_FALSE(result.ok());
        KEEL_CHECK(mentions(result, "identity 7 is also used"));
    }
    {
        Patch patch;
        patch.addOutput("out", 2);
        Setup bad = setup;
        bad.nrt = nullptr;
        const CompileResult result = compile(patch, registry, bad);
        KEEL_CHECK_FALSE(result.ok());
        KEEL_CHECK(mentions(result, "NonRealtime token"));
    }
}

KEEL_TEST(graph_compiler_assigns_buffers_by_liveness_and_in_place) {
    const base::NonRealtime nrt;
    const NodeRegistry registry = testRegistry();
    const Setup setup = setupFor(nrt, 64);

    // in -> gain -> delay -> meter -> out: every stage is in place, so one buffer serves the chain.
    Patch patch;
    patch.addInput("in", 2);
    patch.addOutput("out", 2);
    const std::uint32_t gain = patch.addNode(1, "gain", "g", valueConfig("gain", 0.5));
    const std::uint32_t delay = patch.addNode(2, "delay", "d", valueConfig("frames", 3));
    const std::uint32_t meter = patch.addNode(3, "meter", "m");
    patch.connect(PortRef::graphInput(0), PortRef::of(gain, 0));
    patch.connect(PortRef::of(gain, 0), PortRef::of(delay, 0));
    patch.connect(PortRef::of(delay, 0), PortRef::of(meter, 0));
    patch.connect(PortRef::of(meter, 0), PortRef::graphOutput(0));
    const CompileResult result = compile(patch, registry, setup);
    KEEL_REQUIRE(result.ok());
    const Plan& plan = *result.plan;
    std::printf("%s", plan.describe().c_str());
    KEEL_CHECK_EQ(plan.nodeCount(), 3u);
    KEEL_CHECK_EQ(plan.bufferCount(), 1u); // the gain reads the external input, then everything runs in place
    KEEL_CHECK_EQ(plan.stepCount(), 5u);   // three process steps, the copy to the output, the ring advance
    KEEL_CHECK_EQ(plan.latency(), 0u);
    KEEL_CHECK(plan.steps()[0].kind == StepKind::Process);
    KEEL_CHECK(plan.steps()[3].kind == StepKind::Copy);
    KEEL_CHECK(plan.findNode(2) != nullptr);
    KEEL_CHECK(plan.findNode(9) == nullptr);
    KEEL_CHECK_EQ(plan.indexOf(3), 2u);

    // Fan-out keeps the shared producer alive until both consumers ran: two buffers.
    Patch fan;
    fan.addOutput("a", 2);
    fan.addOutput("b", 2);
    const std::uint32_t source = fan.addNode(1, "const", "src");
    const std::uint32_t ga = fan.addNode(2, "gain", "ga", valueConfig("gain", 0.5));
    const std::uint32_t gb = fan.addNode(3, "gain", "gb", valueConfig("gain", 2.0));
    fan.connect(PortRef::of(source, 0), PortRef::of(ga, 0));
    fan.connect(PortRef::of(source, 0), PortRef::of(gb, 0));
    fan.connect(PortRef::of(ga, 0), PortRef::graphOutput(0));
    fan.connect(PortRef::of(gb, 0), PortRef::graphOutput(1));
    const CompileResult fanResult = compile(fan, registry, setup);
    KEEL_REQUIRE(fanResult.ok());
    std::printf("%s", fanResult.plan->describe().c_str());
    // The source and both gains' outputs. Until 2026-11-12 there were two: the second gain ran in
    // place on the source, which is dead for it in the order nodes are emitted in and is being read
    // by the first gain at that moment in a parallel block, where the two gains are tasks of one
    // level (graph_parallel_a_node_output_with_two_consumers_is_read_by_both_before_it_is_reused).
    KEEL_CHECK_EQ(fanResult.plan->bufferCount(), 3u);
}

KEEL_TEST(graph_compiler_propagates_and_compensates_latency) {
    const base::NonRealtime nrt;
    const NodeRegistry registry = testRegistry();
    const Setup setup = setupFor(nrt, 64);

    // Two paths from the input to the output: a look-ahead stage of 20 frames and a plain gain.
    Patch patch;
    patch.addInput("in", 1);
    patch.addOutput("out", 1);
    const std::uint32_t look = patch.addNode(1, "latency", "look", valueConfig("frames", 20));
    const std::uint32_t gain = patch.addNode(2, "gain", "g");
    patch.connect(PortRef::graphInput(0), PortRef::of(look, 0));
    patch.connect(PortRef::graphInput(0), PortRef::of(gain, 0));
    patch.connect(PortRef::of(look, 0), PortRef::graphOutput(0));
    patch.connect(PortRef::of(gain, 0), PortRef::graphOutput(0));
    {
        const CompileResult result = compile(patch, registry, setup);
        KEEL_REQUIRE(result.ok());
        KEEL_CHECK_EQ(result.plan->latency(), 20u);
        std::printf("%s", result.plan->describe().c_str());
        bool hasDelay = false;
        for (const Step& step : result.plan->steps()) {
            hasDelay = hasDelay || step.kind == StepKind::Delay;
        }
        KEEL_CHECK(hasDelay); // the gain path is delayed to meet the look-ahead path
    }
    patch.alignLatency = false;
    {
        const CompileResult result = compile(patch, registry, setup);
        KEEL_REQUIRE(result.ok());
        KEEL_CHECK_EQ(result.plan->latency(), 20u);
        bool hasDelay = false;
        for (const Step& step : result.plan->steps()) {
            hasDelay = hasDelay || step.kind == StepKind::Delay;
        }
        KEEL_CHECK_FALSE(hasDelay);
    }
    // A bypassed look-ahead stage contributes no latency.
    patch.alignLatency = true;
    patch.nodes[look].bypassed = true;
    {
        const CompileResult result = compile(patch, registry, setup);
        KEEL_REQUIRE(result.ok());
        KEEL_CHECK_EQ(result.plan->latency(), 0u);
    }
}
