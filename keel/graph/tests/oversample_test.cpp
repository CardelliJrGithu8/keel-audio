// Oversample groups: lowering diagnostics, the aliasing benefit of a waveshaper inside a 4x
// group, exact integer latency through a group, block-partition independence, state adoption
// through a swap, and realtime safety.

#include "test_nodes.hpp"

#include <keel/dsp/fft.hpp>
#include <keel/graph/oversample_group.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <cmath>
#include <cstdio>
#include <numbers>
#include <string>
#include <vector>

using namespace keel;
using namespace keel::graph;
using namespace keel::graph::testing;

namespace {

constexpr Frames kMax = 64;
const std::vector<Frames> kWhole = {64};
const std::vector<Frames> kCut = {1, 7, 64, 13, 50, 2, 33};
constexpr std::uint32_t kN = 4096;

float ramp(std::uint32_t, std::uint32_t, base::SamplePosition position) { return 0.001f * static_cast<float>(position); }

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

/// in -> shape(drive) -> out, with the shaper optionally inside a group of `factor`.
Patch shaperPatch(std::uint32_t factor, double drive) {
    Patch patch;
    patch.addInput("in", 1);
    patch.addOutput("out", 1);
    const std::uint32_t shape = patch.addNode(1, "shape", "shape", valueConfig("drive", drive));
    patch.connect(PortRef::graphInput(0), PortRef::of(shape, 0));
    patch.connect(PortRef::of(shape, 0), PortRef::graphOutput(0));
    if (factor > 1) {
        patch.addGroup(100, factor, {shape});
    }
    return patch;
}

/// Ratio (dB) of the energy outside the fundamental's bin to the fundamental, for a tone at
/// `cycles` / kN through `plan`, analysed after `settle` frames.
float aliasLevelDb(const base::NonRealtime& nrt, Plan& plan, std::uint32_t cycles, std::int64_t settle) {
    const auto toneFill = [&](std::uint32_t, std::uint32_t, base::SamplePosition position) {
        return static_cast<float>(0.9 * std::sin(2.0 * std::numbers::pi * cycles * static_cast<double>(position) / kN));
    };
    const std::vector<std::vector<float>> out = render(plan, kMax, settle + kN, kWhole, toneFill);
    std::vector<float> block(out[0].begin() + settle, out[0].begin() + settle + kN);
    dsp::RealFft fft(nrt, kN);
    std::vector<dsp::Complex> bins(fft.bins());
    fft.forward(block, bins);
    double fundamental = 0.0;
    double rest = 0.0;
    for (std::uint32_t k = 1; k < bins.size(); ++k) {
        const double energy = static_cast<double>(bins[k].magnitudeSquared());
        if (k == cycles) {
            fundamental += energy;
        } else {
            rest += energy;
        }
    }
    return static_cast<float>(10.0 * std::log10(rest / fundamental));
}

} // namespace

KEEL_TEST(graph_oversample_lowering_reports_bad_groups) {
    const base::NonRealtime nrt;
    const NodeRegistry registry = testRegistry();
    const Setup setup = setupFor(nrt, kMax);
    {
        Patch patch = shaperPatch(1, 2.0);
        patch.addGroup(100, 3, {0});
        KEEL_CHECK(mentions(compile(patch, registry, setup), "factor must be 2 or 4"));
    }
    {
        Patch patch = shaperPatch(1, 2.0);
        patch.addGroup(100, 2, {0});
        patch.addGroup(101, 2, {0});
        KEEL_CHECK(mentions(compile(patch, registry, setup), "is already in group 0"));
    }
    {
        Patch patch = shaperPatch(1, 2.0);
        patch.addGroup(100, 2, {7});
        KEEL_CHECK(mentions(compile(patch, registry, setup), "node 7 does not exist"));
    }
    {
        Patch patch = shaperPatch(1, 2.0);
        patch.addGroup(1, 2, {0}); // collides with the shaper's identity
        KEEL_CHECK(mentions(compile(patch, registry, setup), "is also used by node"));
    }
    {
        Patch patch = shaperPatch(1, 2.0);
        const std::uint32_t gain = patch.addNode(2, "gain", "g", valueConfig("gain", 0.5));
        patch.connectFeedback(PortRef::of(0, 0), PortRef::of(gain, 0), 100);
        patch.connect(PortRef::of(gain, 0), PortRef::of(0, 0));
        patch.addGroup(100, 2, {0});
        KEEL_CHECK(mentions(compile(patch, registry, setup), "may not cross an oversample group"));
    }
    {
        Patch patch = shaperPatch(1, 2.0);
        patch.nodes[0].kind = "no-such-kind";
        patch.addGroup(100, 2, {0});
        const CompileResult result = compile(patch, registry, setup);
        KEEL_CHECK(mentions(result, "inner patch did not compile"));
        KEEL_CHECK(mentions(result, "unknown node kind"));
    }
}

KEEL_TEST(graph_oversample_group_reduces_aliasing_of_a_waveshaper) {
    const base::NonRealtime nrt;
    const NodeRegistry registry = testRegistry();
    const Setup setup = setupFor(nrt, kMax);
    // 0.244 fs: every harmonic of the shaped tone lies above the fold, so all energy outside the
    // fundamental's bin is aliasing.
    constexpr std::uint32_t cycles = 1001;
    float plain = 0.0f;
    float x2 = 0.0f;
    float x4 = 0.0f;
    {
        CompileResult result = compile(shaperPatch(1, 4.0), registry, setup);
        KEEL_REQUIRE(result.ok());
        plain = aliasLevelDb(nrt, *result.plan, cycles, 0);
    }
    {
        CompileResult result = compile(shaperPatch(2, 4.0), registry, setup);
        KEEL_REQUIRE(result.ok());
        std::printf("%s", result.plan->describe().c_str());
        x2 = aliasLevelDb(nrt, *result.plan, cycles, 256);
    }
    {
        CompileResult result = compile(shaperPatch(4, 4.0), registry, setup);
        KEEL_REQUIRE(result.ok());
        x4 = aliasLevelDb(nrt, *result.plan, cycles, 256);
    }
    std::printf("waveshaper aliasing (energy outside the fundamental): plain %.1f dB, x2 %.1f dB, x4 %.1f dB\n",
                static_cast<double>(plain), static_cast<double>(x2), static_cast<double>(x4));
    KEEL_CHECK(plain > -25.0f);      // a hard drive aliases audibly at 1x
    KEEL_CHECK(x2 < plain - 15.0f);  // 2x removes the first fold
    KEEL_CHECK(x4 < x2 - 10.0f);     // 4x removes more
    KEEL_CHECK(x4 < -50.0f);         // measured -56 dB: the 13th harmonic of tanh(4x) survives the second stage's transition band
}

KEEL_TEST(graph_oversample_group_has_exact_latency_and_is_partition_independent) {
    const base::NonRealtime nrt;
    const NodeRegistry registry = testRegistry();
    const Setup setup = setupFor(nrt, kMax);

    // A look-ahead of 5 inner samples inside a 4x group: 62 * 3 + 5 = 191 inner samples, padded to
    // 192, is 48 outer frames.
    Patch patch;
    patch.addInput("in", 1);
    patch.addOutput("out", 1);
    const std::uint32_t look = patch.addNode(1, "latency", "look", valueConfig("frames", 5));
    const std::uint32_t pass = patch.addNode(2, "pass", "p");
    patch.connect(PortRef::graphInput(0), PortRef::of(look, 0));
    patch.connect(PortRef::of(look, 0), PortRef::of(pass, 0));
    patch.connect(PortRef::of(pass, 0), PortRef::graphOutput(0));
    patch.addGroup(100, 4, {look, pass});
    CompileResult result = compile(patch, registry, setup);
    KEEL_REQUIRE(result.ok());
    std::printf("%s", result.plan->describe().c_str());
    KEEL_CHECK_EQ(result.plan->latency(), 48u);
    KEEL_CHECK_EQ(result.plan->nodeCount(), 1u); // the group replaced its two members
    auto* group = static_cast<GroupNode*>(result.plan->findNode(100));
    KEEL_REQUIRE(group != nullptr);
    KEEL_CHECK_EQ(group->factor(), 4u);
    KEEL_CHECK_EQ(group->inner()->nodeCount(), 2u);
    KEEL_CHECK_EQ(group->inner()->latency(), 5u);

    // An impulse arrives exactly latency() frames later.
    const auto impulse = [](std::uint32_t, std::uint32_t, base::SamplePosition position) { return position == 100 ? 1.0f : 0.0f; };
    const std::vector<std::vector<float>> out = render(*result.plan, kMax, 400, kWhole, impulse);
    std::size_t peak = 0;
    for (std::size_t i = 1; i < out[0].size(); ++i) {
        if (std::fabs(out[0][i]) > std::fabs(out[0][peak])) {
            peak = i;
        }
    }
    KEEL_CHECK_EQ(peak, static_cast<std::size_t>(100 + 48));
    KEEL_CHECK(out[0][peak] > 0.85f);

    // The same under a cut-up plan, bit for bit; and latency alignment against a parallel path.
    CompileResult again = compile(patch, registry, setup);
    KEEL_REQUIRE(again.ok());
    const std::vector<std::vector<float>> cut = render(*again.plan, kMax, 400, kCut, impulse);
    KEEL_CHECK(cut[0] == out[0]);

    Patch parallel = patch;
    parallel.connect(PortRef::graphInput(0), PortRef::graphOutput(0)); // a direct path: compensated by 48
    CompileResult aligned = compile(parallel, registry, setup);
    KEEL_REQUIRE(aligned.ok());
    KEEL_CHECK_EQ(aligned.plan->latency(), 48u);
    const std::vector<std::vector<float>> both = render(*aligned.plan, kMax, 400, kCut, impulse);
    KEEL_CHECK(both[0][148] > 1.85f); // both arrivals coincide
}

KEEL_TEST(graph_oversample_group_carries_state_across_a_swap_and_is_realtime_safe) {
    const base::NonRealtime nrt;
    const NodeRegistry registry = testRegistry();
    const Setup setup = setupFor(nrt, kMax);

    Patch patch;
    patch.addInput("in", 2);
    patch.addOutput("out", 2);
    const std::uint32_t delay = patch.addNode(1, "delay", "d", valueConfig("frames", 30));
    const std::uint32_t shape = patch.addNode(2, "shape", "s", valueConfig("drive", 1.5));
    patch.connect(PortRef::graphInput(0), PortRef::of(delay, 0));
    patch.connect(PortRef::of(delay, 0), PortRef::of(shape, 0));
    patch.connect(PortRef::of(shape, 0), PortRef::graphOutput(0));
    patch.addGroup(100, 2, {delay, shape});

    CompileResult reference = compile(patch, registry, setup);
    KEEL_REQUIRE(reference.ok());
    const std::vector<std::vector<float>> whole = render(*reference.plan, kMax, 600, kCut, ramp);

    // Control: the same plan continuing after a restart of the block pattern (no swap at all).
    {
        CompileResult alt = compile(patch, registry, setup);
        KEEL_REQUIRE(alt.ok());
        const std::vector<std::vector<float>> altHead = render(*alt.plan, kMax, 200, kCut, ramp);
        const std::vector<std::vector<float>> altTail = render(*alt.plan, kMax, 400, kCut, ramp, 200);
        std::vector<float> altJoined = altHead[0];
        altJoined.insert(altJoined.end(), altTail[0].begin(), altTail[0].end());
        for (std::size_t i = 0; i < altJoined.size(); ++i) {
            if (altJoined[i] != whole[0][i]) {
                std::printf("no-swap continuation differs first at %zu: %.6g vs %.6g\n", i, static_cast<double>(altJoined[i]),
                            static_cast<double>(whole[0][i]));
                break;
            }
        }
        KEEL_CHECK(altJoined == whole[0]);
    }

    CompileResult first = compile(patch, registry, setup);
    KEEL_REQUIRE(first.ok());
    const std::vector<std::vector<float>> head = render(*first.plan, kMax, 200, kCut, ramp);
    Patch edited = patch;
    const std::uint32_t meter = edited.addNode(3, "meter", "m"); // outside the group
    edited.connect(PortRef::of(shape, 0), PortRef::of(meter, 0));
    CompileResult second = compile(edited, registry, setup);
    KEEL_REQUIRE(second.ok());
    KEEL_CHECK_EQ(second.plan->adoptStateFrom(*first.plan), 1u); // the group (its inner delay and resamplers)
    const std::vector<std::vector<float>> tail = render(*second.plan, kMax, 400, kCut, ramp, 200);
    std::vector<float> joined = head[0];
    joined.insert(joined.end(), tail[0].begin(), tail[0].end());
    for (std::size_t i = 0; i < joined.size(); ++i) {
        if (joined[i] != whole[0][i]) {
            std::printf("joined stream differs first at %zu: %.6g vs %.6g (head is %zu frames)\n", i, static_cast<double>(joined[i]), static_cast<double>(whole[0][i]), head[0].size());
            break;
        }
    }
    KEEL_CHECK(joined == whole[0]);
    KEEL_CHECK(second.plan->describe().find("oversample x2") != std::string::npos);

    // A different factor refuses the old state.
    Patch refactored = patch;
    refactored.groups[0].factor = 4;
    CompileResult third = compile(refactored, registry, setup);
    KEEL_REQUIRE(third.ok());
    KEEL_CHECK_EQ(third.plan->adoptStateFrom(*first.plan), 0u);

    // Realtime safety of a group's process, adoption and reset.
    Rig rig(*third.plan, kMax);
    std::vector<std::vector<float>> collected;
    rig.run(*third.plan, kMax, 0, ramp, collected);
    audio::Buffer<float> in(nrt, 2, kMax);
    audio::Buffer<float> out(nrt, 2, kMax);
    const audio::View<const float> inViews[] = {in.view()};
    const audio::View<float> outViews[] = {out.view()};
    Plan& planA = *second.plan;
    Plan& planB = *reference.plan;
    KEEL_CHECK_REALTIME_SAFE("oversampled plan execute, adopt and reset", [&]() noexcept {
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
