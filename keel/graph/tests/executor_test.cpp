// Executing plans: routing and summing, delays and feedback aligned to the absolute position,
// latency compensation, bypass, block-partition independence, reset, state adoption across
// plans, and realtime safety.

#include "test_nodes.hpp"

#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <cmath>
#include <cstdio>
#include <vector>

using namespace keel;
using namespace keel::graph;
using namespace keel::graph::testing;

namespace {

constexpr Frames kMax = 64;
const std::vector<Frames> kWhole = {64};
const std::vector<Frames> kCut = {1, 7, 64, 13, 50, 2, 33};

float ramp(std::uint32_t, std::uint32_t, base::SamplePosition position) { return 0.001f * static_cast<float>(position); }

} // namespace

KEEL_TEST(graph_executor_routes_sums_and_delays) {
    const base::NonRealtime nrt;
    const NodeRegistry registry = testRegistry();
    const Setup setup = setupFor(nrt, kMax);

    // in -> gain 0.5 -> delay 3 -> out
    Patch chain;
    chain.addInput("in", 2);
    chain.addOutput("out", 2);
    const std::uint32_t gain = chain.addNode(1, "gain", "g", valueConfig("gain", 0.5));
    const std::uint32_t delay = chain.addNode(2, "delay", "d", valueConfig("frames", 3));
    chain.connect(PortRef::graphInput(0), PortRef::of(gain, 0));
    chain.connect(PortRef::of(gain, 0), PortRef::of(delay, 0));
    chain.connect(PortRef::of(delay, 0), PortRef::graphOutput(0));
    CompileResult result = compile(chain, registry, setup);
    KEEL_REQUIRE(result.ok());
    const std::vector<std::vector<float>> out = render(*result.plan, kMax, 500, kWhole, ramp);
    KEEL_REQUIRE_EQ(out.size(), 1u);
    KEEL_CHECK_EQ(out[0][0], 0.0f);
    KEEL_CHECK_EQ(out[0][2], 0.0f);
    KEEL_CHECK_NEAR(out[0][3], 0.0f, 1e-7f);
    KEEL_CHECK_NEAR(out[0][103], 0.5f * 0.100f, 1e-6f); // in[100] * 0.5

    // Two constants summed into the output, and into a gain's input.
    Patch fanIn;
    fanIn.addOutput("out", 2);
    const std::uint32_t one = fanIn.addNode(1, "const", "one", valueConfig("value", 1.0));
    const std::uint32_t two = fanIn.addNode(2, "const", "two", valueConfig("value", 2.0));
    const std::uint32_t half = fanIn.addNode(3, "gain", "half", valueConfig("gain", 0.5));
    fanIn.connect(PortRef::of(one, 0), PortRef::of(half, 0));
    fanIn.connect(PortRef::of(two, 0), PortRef::of(half, 0));
    fanIn.connect(PortRef::of(half, 0), PortRef::graphOutput(0));
    fanIn.connect(PortRef::of(two, 0), PortRef::graphOutput(0));
    result = compile(fanIn, registry, setup);
    KEEL_REQUIRE(result.ok());
    std::printf("%s", result.plan->describe().c_str());
    const std::vector<std::vector<float>> summed = render(*result.plan, kMax, 100, kCut, ramp);
    KEEL_CHECK_EQ(summed[0][0], 3.5f); // (1 + 2) * 0.5 + 2
    KEEL_CHECK_EQ(summed[0][99], 3.5f);

    // Fan-out: one source, two consumers with different gains.
    Patch fanOut;
    fanOut.addOutput("a", 2);
    fanOut.addOutput("b", 2);
    const std::uint32_t source = fanOut.addNode(1, "const", "src", valueConfig("value", 1.0));
    const std::uint32_t ga = fanOut.addNode(2, "gain", "ga", valueConfig("gain", 0.5));
    const std::uint32_t gb = fanOut.addNode(3, "gain", "gb", valueConfig("gain", 2.0));
    fanOut.connect(PortRef::of(source, 0), PortRef::of(ga, 0));
    fanOut.connect(PortRef::of(source, 0), PortRef::of(gb, 0));
    fanOut.connect(PortRef::of(ga, 0), PortRef::graphOutput(0));
    fanOut.connect(PortRef::of(gb, 0), PortRef::graphOutput(1));
    result = compile(fanOut, registry, setup);
    KEEL_REQUIRE(result.ok());
    const std::vector<std::vector<float>> split = render(*result.plan, kMax, 70, kCut, ramp);
    KEEL_CHECK_EQ(split[0][10], 0.5f);
    KEEL_CHECK_EQ(split[1][10], 2.0f);

    // An unconnected output is silence; an explicit sum node adds its ports.
    Patch sum;
    sum.addOutput("out", 2);
    sum.addOutput("silent", 2);
    const std::uint32_t s = sum.addNode(1, "sum", "s", valueConfig("inputs", 3));
    const std::uint32_t c1 = sum.addNode(2, "const", "c1", valueConfig("value", 1.0));
    const std::uint32_t c2 = sum.addNode(3, "const", "c2", valueConfig("value", 4.0));
    sum.connect(PortRef::of(c1, 0), PortRef::of(s, 0));
    sum.connect(PortRef::of(c2, 0), PortRef::of(s, 2)); // port 1 unconnected: silence
    sum.connect(PortRef::of(s, 0), PortRef::graphOutput(0));
    result = compile(sum, registry, setup);
    KEEL_REQUIRE(result.ok());
    const std::vector<std::vector<float>> sums = render(*result.plan, kMax, 10, kWhole, ramp);
    KEEL_CHECK_EQ(sums[0][5], 5.0f);
    KEEL_CHECK_EQ(sums[1][5], 0.0f);
}

KEEL_TEST(graph_executor_feedback_is_aligned_to_the_absolute_position) {
    const base::NonRealtime nrt;
    const NodeRegistry registry = testRegistry();
    const Setup setup = setupFor(nrt, kMax);

    // An impulse into a gain of 0.5 whose output feeds back into its own input through a delay of
    // 100 frames: impulses of 1, 0.5, 0.25 ... every 100 frames.
    Patch patch;
    patch.addOutput("out", 1);
    const std::uint32_t impulse = patch.addNode(1, "impulse", "i", valueConfig("at", 5));
    const std::uint32_t gain = patch.addNode(2, "gain", "g", valueConfig("gain", 0.5));
    patch.connect(PortRef::of(impulse, 0), PortRef::of(gain, 0));
    patch.connectFeedback(PortRef::of(gain, 0), PortRef::of(gain, 0), 100);
    patch.connect(PortRef::of(gain, 0), PortRef::graphOutput(0));
    CompileResult result = compile(patch, registry, setup);
    KEEL_REQUIRE(result.ok());
    std::printf("%s", result.plan->describe().c_str());
    const std::vector<std::vector<float>> whole = render(*result.plan, kMax, 400, kWhole, ramp);
    KEEL_CHECK_EQ(whole[0][5], 0.5f);
    KEEL_CHECK_EQ(whole[0][105], 0.25f);
    KEEL_CHECK_EQ(whole[0][205], 0.125f);
    KEEL_CHECK_EQ(whole[0][305], 0.0625f);
    KEEL_CHECK_EQ(whole[0][104], 0.0f);
    KEEL_CHECK_EQ(whole[0][106], 0.0f);

    // The same under a cut-up block plan, bit for bit (the ring is indexed by absolute position).
    result = compile(patch, registry, setup);
    KEEL_REQUIRE(result.ok());
    const std::vector<std::vector<float>> cut = render(*result.plan, kMax, 400, kCut, ramp);
    KEEL_CHECK(cut[0] == whole[0]);

    // A declared delay below the maximum block is raised to it.
    Patch shortLoop = patch;
    shortLoop.connections[1].feedbackDelay = 10;
    result = compile(shortLoop, registry, setup);
    KEEL_REQUIRE(result.ok());
    const std::vector<std::vector<float>> raised = render(*result.plan, kMax, 200, kCut, ramp);
    KEEL_CHECK_EQ(raised[0][5], 0.5f);
    KEEL_CHECK_EQ(raised[0][15], 0.0f);
    KEEL_CHECK_EQ(raised[0][5 + 64], 0.25f);
    KEEL_CHECK_EQ(raised[0][5 + 128], 0.125f);

    // Zero-length calls neither write nor advance anything; reset clears the loop.
    Rig rig(*result.plan, kMax);
    std::vector<std::vector<float>> collected;
    rig.run(*result.plan, 0, 0, ramp, collected);
    KEEL_CHECK(collected.empty() || collected[0].empty());
    result.plan->reset();
    const std::vector<std::vector<float>> again = render(*result.plan, kMax, 200, kWhole, ramp);
    KEEL_CHECK(again[0] == raised[0]);
}

KEEL_TEST(graph_executor_compensates_latency_and_bypasses) {
    const base::NonRealtime nrt;
    const NodeRegistry registry = testRegistry();
    const Setup setup = setupFor(nrt, kMax);

    Patch patch;
    patch.addInput("in", 1);
    patch.addOutput("out", 1);
    const std::uint32_t look = patch.addNode(1, "latency", "look", valueConfig("frames", 20));
    const std::uint32_t gain = patch.addNode(2, "gain", "g");
    patch.connect(PortRef::graphInput(0), PortRef::of(look, 0));
    patch.connect(PortRef::graphInput(0), PortRef::of(gain, 0));
    patch.connect(PortRef::of(look, 0), PortRef::graphOutput(0));
    patch.connect(PortRef::of(gain, 0), PortRef::graphOutput(0));
    CompileResult result = compile(patch, registry, setup);
    KEEL_REQUIRE(result.ok());
    KEEL_CHECK_EQ(result.plan->latency(), 20u);
    const std::vector<std::vector<float>> aligned = render(*result.plan, kMax, 300, kCut, ramp);
    KEEL_CHECK_EQ(aligned[0][10], 0.0f);                 // both paths still inside their delay
    KEEL_CHECK_NEAR(aligned[0][120], 2.0f * 0.100f, 1e-6f); // in[100] arrives twice at frame 120

    patch.alignLatency = false;
    result = compile(patch, registry, setup);
    KEEL_REQUIRE(result.ok());
    const std::vector<std::vector<float>> misaligned = render(*result.plan, kMax, 300, kCut, ramp);
    KEEL_CHECK_NEAR(misaligned[0][120], 0.120f + 0.100f, 1e-6f); // in[120] + in[100]

    // Alignment at a node input: two paths meeting at a sum node.
    Patch atNode;
    atNode.addInput("in", 1);
    atNode.addOutput("out", 1);
    const std::uint32_t look2 = atNode.addNode(1, "latency", "look", valueConfig("frames", 7));
    const std::uint32_t s = atNode.addNode(2, "sum", "s", valueConfig("inputs", 2));
    atNode.connect(PortRef::graphInput(0), PortRef::of(look2, 0));
    atNode.connect(PortRef::of(look2, 0), PortRef::of(s, 0));
    atNode.connect(PortRef::graphInput(0), PortRef::of(s, 1));
    atNode.connect(PortRef::of(s, 0), PortRef::graphOutput(0));
    result = compile(atNode, registry, setup);
    KEEL_REQUIRE(result.ok());
    KEEL_CHECK_EQ(result.plan->latency(), 7u);
    const std::vector<std::vector<float>> node = render(*result.plan, kMax, 100, kCut, ramp);
    KEEL_CHECK_NEAR(node[0][57], 2.0f * 0.050f, 1e-6f);

    // Bypass: the gain becomes a copy.
    Patch bypass;
    bypass.addInput("in", 1);
    bypass.addOutput("out", 1);
    const std::uint32_t g = bypass.addNode(1, "gain", "g", valueConfig("gain", 0.5));
    bypass.nodes[g].bypassed = true;
    bypass.connect(PortRef::graphInput(0), PortRef::of(g, 0));
    bypass.connect(PortRef::of(g, 0), PortRef::graphOutput(0));
    result = compile(bypass, registry, setup);
    KEEL_REQUIRE(result.ok());
    const std::vector<std::vector<float>> passed = render(*result.plan, kMax, 100, kWhole, ramp);
    KEEL_CHECK_EQ(passed[0][50], 0.050f);

    // Meter: peak of the last block per channel.
    Patch metered;
    metered.addInput("in", 2);
    metered.addOutput("out", 2);
    const std::uint32_t m = metered.addNode(9, "meter", "m");
    metered.connect(PortRef::graphInput(0), PortRef::of(m, 0));
    metered.connect(PortRef::of(m, 0), PortRef::graphOutput(0));
    result = compile(metered, registry, setup);
    KEEL_REQUIRE(result.ok());
    static_cast<void>(render(*result.plan, kMax, 128, kWhole, ramp));
    auto* meter = static_cast<MeterNode*>(result.plan->findNode(9));
    KEEL_REQUIRE(meter != nullptr);
    KEEL_CHECK_NEAR(meter->peak(0), 0.127f, 1e-6f);
    KEEL_CHECK_EQ(meter->blocks(), 2u);
}

KEEL_TEST(graph_executor_is_partition_independent_and_adopts_state) {
    const base::NonRealtime nrt;
    const NodeRegistry registry = testRegistry();
    const Setup setup = setupFor(nrt, kMax);

    // in -> delay 37 -> gain 0.5 -> out, plus a feedback loop and a compensation line.
    Patch patch;
    patch.addInput("in", 1);
    patch.addOutput("out", 1);
    const std::uint32_t delay = patch.addNode(1, "delay", "d", valueConfig("frames", 37));
    const std::uint32_t gain = patch.addNode(2, "gain", "g", valueConfig("gain", 0.5));
    const std::uint32_t look = patch.addNode(3, "latency", "look", valueConfig("frames", 11));
    patch.connect(PortRef::graphInput(0), PortRef::of(delay, 0));
    patch.connect(PortRef::of(delay, 0), PortRef::of(gain, 0));
    patch.connectFeedback(PortRef::of(gain, 0), PortRef::of(delay, 0), 90);
    patch.connect(PortRef::of(gain, 0), PortRef::of(look, 0));
    patch.connect(PortRef::of(look, 0), PortRef::graphOutput(0));
    patch.connect(PortRef::of(gain, 0), PortRef::graphOutput(0)); // needs an 11-frame compensation line

    CompileResult a = compile(patch, registry, setup);
    KEEL_REQUIRE(a.ok());
    const std::vector<std::vector<float>> whole = render(*a.plan, kMax, 600, kWhole, ramp);
    CompileResult b = compile(patch, registry, setup);
    KEEL_REQUIRE(b.ok());
    const std::vector<std::vector<float>> cut = render(*b.plan, kMax, 600, kCut, ramp);
    KEEL_CHECK(whole[0] == cut[0]);
    KEEL_CHECK(whole[0][300] != 0.0f);

    // State adoption: run plan A for 200 frames, then a fresh plan B (same patch plus a meter)
    // adopts A's state and continues; the joined stream equals the uninterrupted one.
    CompileResult first = compile(patch, registry, setup);
    KEEL_REQUIRE(first.ok());
    const std::vector<std::vector<float>> head = render(*first.plan, kMax, 200, kCut, ramp);
    Patch edited = patch;
    const std::uint32_t meter = edited.addNode(4, "meter", "m");
    edited.connect(PortRef::of(gain, 0), PortRef::of(meter, 0)); // a new branch; every old connection keeps its history
    CompileResult second = compile(edited, registry, setup);
    KEEL_REQUIRE(second.ok());
    const std::uint32_t adopted = second.plan->adoptStateFrom(*first.plan);
    KEEL_CHECK_EQ(adopted, 2u); // the delay and the look-ahead carry state; the gain and meter do not
    const std::vector<std::vector<float>> tail = render(*second.plan, kMax, 400, kCut, ramp, 200);
    std::vector<float> joined = head[0];
    joined.insert(joined.end(), tail[0].begin(), tail[0].end());
    std::size_t firstDifference = joined.size();
    for (std::size_t i = 0; i < joined.size(); ++i) {
        if (joined[i] != whole[0][i]) {
            firstDifference = i;
            break;
        }
    }
    if (firstDifference != joined.size()) {
        std::printf("joined stream differs first at %zu: %g vs %g\n", firstDifference, static_cast<double>(joined[firstDifference]), static_cast<double>(whole[0][firstDifference]));
    }
    KEEL_CHECK(joined == whole[0]);
    KEEL_CHECK(static_cast<MeterNode*>(second.plan->findNode(4))->blocks() > 0u);

    // Rerouting a path through a new connection gives that connection no history: the
    // compensation line of the new edge starts silent, so the join is not seamless there.
    Patch rerouted = patch;
    const std::uint32_t tap = rerouted.addNode(5, "meter", "tap");
    rerouted.connections.pop_back();
    rerouted.connect(PortRef::of(gain, 0), PortRef::of(tap, 0));
    rerouted.connect(PortRef::of(tap, 0), PortRef::graphOutput(0));
    CompileResult reroutedPlan = compile(rerouted, registry, setup);
    KEEL_REQUIRE(reroutedPlan.ok());
    CompileResult warm = compile(patch, registry, setup);
    KEEL_REQUIRE(warm.ok());
    static_cast<void>(render(*warm.plan, kMax, 200, kCut, ramp));
    KEEL_CHECK_EQ(reroutedPlan.plan->adoptStateFrom(*warm.plan), 2u);
    const std::vector<std::vector<float>> reroutedTail = render(*reroutedPlan.plan, kMax, 100, kCut, ramp, 200);
    KEEL_CHECK(reroutedTail[0][0] != whole[0][200]); // the first 11 frames lack the direct path
    KEEL_CHECK_EQ(reroutedTail[0][11], whole[0][211]); // then the new line has caught up

    // Without adoption the fresh plan starts from silence and differs.
    CompileResult third = compile(edited, registry, setup);
    KEEL_REQUIRE(third.ok());
    const std::vector<std::vector<float>> cold = render(*third.plan, kMax, 400, kCut, ramp, 200);
    KEEL_CHECK(cold[0] != tail[0]);

    // A layout change (different delay length) refuses the old block.
    Patch resized = patch;
    resized.nodes[delay].config.values["frames"] = 5000;
    CompileResult fourth = compile(resized, registry, setup);
    KEEL_REQUIRE(fourth.ok());
    KEEL_CHECK_EQ(fourth.plan->adoptStateFrom(*first.plan), 1u); // only the look-ahead matches
}

KEEL_TEST(graph_executor_is_realtime_safe) {
    const base::NonRealtime nrt;
    const NodeRegistry registry = testRegistry();
    const Setup setup = setupFor(nrt, kMax);
    Patch patch;
    patch.addInput("in", 2);
    patch.addOutput("out", 2);
    const std::uint32_t delay = patch.addNode(1, "delay", "d", valueConfig("frames", 40));
    const std::uint32_t gain = patch.addNode(2, "gain", "g", valueConfig("gain", 0.7));
    const std::uint32_t look = patch.addNode(3, "latency", "look", valueConfig("frames", 9));
    patch.connect(PortRef::graphInput(0), PortRef::of(delay, 0));
    patch.connect(PortRef::of(delay, 0), PortRef::of(gain, 0));
    patch.connectFeedback(PortRef::of(gain, 0), PortRef::of(delay, 0), 100);
    patch.connect(PortRef::of(gain, 0), PortRef::of(look, 0));
    patch.connect(PortRef::of(look, 0), PortRef::graphOutput(0));
    patch.connect(PortRef::graphInput(0), PortRef::graphOutput(0));
    CompileResult a = compile(patch, registry, setup);
    KEEL_REQUIRE(a.ok());
    CompileResult b = compile(patch, registry, setup);
    KEEL_REQUIRE(b.ok());
    Rig rig(*a.plan, kMax);
    std::vector<std::vector<float>> collected;
    rig.run(*a.plan, kMax, 0, ramp, collected);
    Plan& planA = *a.plan;
    Plan& planB = *b.plan;
    audio::Buffer<float> in(nrt, 2, kMax);
    audio::Buffer<float> out(nrt, 2, kMax);
    const audio::View<const float> inViews[] = {in.view()};
    const audio::View<float> outViews[] = {out.view()};
    KEEL_CHECK_REALTIME_SAFE("plan execute, adopt and reset", [&]() noexcept {
        ExecContext context;
        context.inputs = inViews;
        context.outputs = outViews;
        context.frames = kMax;
        context.position = 64;
        planA.execute(context);
        static_cast<void>(planB.adoptStateFrom(planA));
        planB.execute(context);
        planB.reset();
    });
}
