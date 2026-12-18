// Runtime bypass: a parameter lane crossfades a node's dry input with its wet output, with the
// dry path delayed by the node's latency so that toggling never moves the signal in time.

#include "test_nodes.hpp"

#include <keel/params/lane.hpp>
#include <keel/testing/test.hpp>

#include <cmath>
#include <cstdio>
#include <vector>

using namespace keel;
using namespace keel::graph;
using namespace keel::graph::testing;

namespace {

constexpr Frames kMax = 64;
constexpr std::uint32_t kBypassParam = 7;

float ramp(std::uint32_t, std::uint32_t, base::SamplePosition position) { return 0.001f * static_cast<float>(position); }

/// A lane source that answers the bypass parameter with a fixed run (start 0, from -> to over the
/// block) and every other parameter with 0.
class FixedLanes final : public LaneSource {
public:
    FixedLanes(float from, float to) noexcept : from_(from), to_(to) {}
    [[nodiscard]] params::Lane lane(std::uint32_t param, Frames frames) const noexcept override {
        if (param != kBypassParam) {
            return params::Lane::constant(0.0f, frames);
        }
        if (from_ == to_) {
            return params::Lane::constant(from_, frames);
        }
        run_ = params::Run{0, frames, from_, to_, 0};
        return params::Lane::runs(std::span<const params::Run>(&run_, 1), frames);
    }

private:
    float from_;
    float to_;
    mutable params::Run run_{};
};

/// One 64-frame block of the ramp through `plan` with `lanes`, channel 0 of the output.
std::vector<float> block(Plan& plan, const LaneSource& lanes, base::SamplePosition position) {
    base::NonRealtime nrt;
    audio::Buffer<float> in(nrt, 1, kMax);
    audio::Buffer<float> out(nrt, 1, kMax);
    for (Frames f = 0; f < kMax; ++f) {
        in.view().data(0)[f] = ramp(0, 0, position + static_cast<base::SamplePosition>(f));
    }
    const audio::View<const float> inViews[] = {in.view()};
    const audio::View<float> outViews[] = {out.view()};
    ExecContext context;
    context.inputs = inViews;
    context.outputs = outViews;
    context.frames = kMax;
    context.position = position;
    context.lanes = &lanes;
    plan.execute(context);
    return std::vector<float>(out.view().data(0), out.view().data(0) + kMax);
}

} // namespace

KEEL_TEST(graph_runtime_bypass_crossfades_dry_and_wet_per_sample) {
    const base::NonRealtime nrt;
    const NodeRegistry registry = testRegistry();
    const Setup setup = setupFor(nrt, kMax);

    Patch patch;
    patch.addInput("in", 1);
    patch.addOutput("out", 1);
    const std::uint32_t gain = patch.addNode(1, "gain", "g", valueConfig("gain", 0.5));
    patch.nodes[gain].bypassParam = kBypassParam;
    patch.connect(PortRef::graphInput(0), PortRef::of(gain, 0));
    patch.connect(PortRef::of(gain, 0), PortRef::graphOutput(0));
    CompileResult result = compile(patch, registry, setup);
    KEEL_REQUIRE(result.ok());
    std::printf("%s", result.plan->describe().c_str());
    bool hasCrossfade = false;
    for (const Step& step : result.plan->steps()) {
        hasCrossfade = hasCrossfade || step.kind == StepKind::Crossfade;
    }
    KEEL_CHECK(hasCrossfade);
    KEEL_CHECK_EQ(result.plan->bufferCount(), 1u); // the wet output; the dry input is the external slot

    const FixedLanes active(0.0f, 0.0f);
    const FixedLanes bypassed(1.0f, 1.0f);
    const FixedLanes fading(0.0f, 1.0f);
    const std::vector<float> wet = block(*result.plan, active, 1000);
    KEEL_CHECK_NEAR(wet[10], 0.5f * ramp(0, 0, 1010), 1e-6f);
    const std::vector<float> dry = block(*result.plan, bypassed, 1000);
    KEEL_CHECK_NEAR(dry[10], ramp(0, 0, 1010), 1e-6f);
    const std::vector<float> fade = block(*result.plan, fading, 1000);
    float worst = 0.0f;
    for (Frames f = 0; f < kMax; ++f) {
        const float b = static_cast<float>(f) / static_cast<float>(kMax);
        const float in = ramp(0, 0, 1000 + f);
        const float expected = in * b + 0.5f * in * (1.0f - b);
        worst = std::fmax(worst, std::fabs(fade[f] - expected));
    }
    KEEL_CHECK(worst < 1e-6f);
    KEEL_CHECK(fade[0] < fade[63]); // from wet (half) towards dry (full)
}

KEEL_TEST(graph_runtime_bypass_keeps_the_dry_path_aligned_with_latency) {
    const base::NonRealtime nrt;
    const NodeRegistry registry = testRegistry();
    const Setup setup = setupFor(nrt, kMax);

    // A look-ahead stage of 10 frames with runtime bypass: bypassed or not, the output is the
    // input delayed by 10, and the plan reports 10.
    Patch patch;
    patch.addInput("in", 1);
    patch.addOutput("out", 1);
    const std::uint32_t look = patch.addNode(1, "latency", "look", valueConfig("frames", 10));
    patch.nodes[look].bypassParam = kBypassParam;
    patch.connect(PortRef::graphInput(0), PortRef::of(look, 0));
    patch.connect(PortRef::of(look, 0), PortRef::graphOutput(0));
    CompileResult result = compile(patch, registry, setup);
    KEEL_REQUIRE(result.ok());
    std::printf("%s", result.plan->describe().c_str());
    KEEL_CHECK_EQ(result.plan->latency(), 10u);

    const FixedLanes active(0.0f, 0.0f);
    const FixedLanes bypassed(1.0f, 1.0f);
    static_cast<void>(block(*result.plan, active, 0));   // warm up: both memories hold frames 0..63
    const std::vector<float> wet = block(*result.plan, active, 64);
    static_cast<void>(block(*result.plan, bypassed, 128));
    const std::vector<float> dry = block(*result.plan, bypassed, 192);
    KEEL_CHECK_NEAR(wet[20], ramp(0, 0, 64 + 20 - 10), 1e-6f);
    KEEL_CHECK_NEAR(dry[20], ramp(0, 0, 192 + 20 - 10), 1e-6f);

    // Toggling inside a block: dry and wet agree sample for sample here, so the fade is invisible.
    const FixedLanes fading(0.0f, 1.0f);
    const std::vector<float> fade = block(*result.plan, fading, 256);
    float worst = 0.0f;
    for (Frames f = 0; f < kMax; ++f) {
        worst = std::fmax(worst, std::fabs(fade[f] - ramp(0, 0, 256 + f - 10)));
    }
    KEEL_CHECK(worst < 1e-6f);

    // The dry delay line's memory carries across a swap like any other state.
    CompileResult second = compile(patch, registry, setup);
    KEEL_REQUIRE(second.ok());
    KEEL_CHECK_EQ(second.plan->adoptStateFrom(*result.plan), 1u); // the look-ahead node
    const std::vector<float> after = block(*second.plan, bypassed, 320);
    KEEL_CHECK_NEAR(after[0], ramp(0, 0, 320 - 10), 1e-6f); // the dry line remembered frames 310..319
}
