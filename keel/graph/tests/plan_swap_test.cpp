// The publish / adopt / retire protocol: adoption at a block boundary with state continuity,
// superseded plans returned to Control, reclamation only after the generation is finished,
// skipped adoption when the retire lane is full, and drain.

#include "test_nodes.hpp"

#include <keel/graph/plan_swap.hpp>
#include <keel/graph/runtime.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <cstdio>
#include <vector>

using namespace keel;
using namespace keel::graph;
using namespace keel::graph::testing;

namespace {

constexpr Frames kMax = 64;
const std::vector<Frames> kCut = {1, 7, 64, 13, 50, 2, 33};

float ramp(std::uint32_t, std::uint32_t, base::SamplePosition position) { return 0.001f * static_cast<float>(position); }

Patch statefulPatch() {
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
    patch.connect(PortRef::of(gain, 0), PortRef::graphOutput(0));
    return patch;
}

/// Runs blocks through a Runtime (adopt, execute, finish) and collects channel 0 of output 0.
struct SwapRig {
    base::NonRealtime nrt;
    audio::Buffer<float> in;
    audio::Buffer<float> out;
    std::vector<float> collected;

    SwapRig() : in(nrt, 1, kMax), out(nrt, 1, kMax) {}

    void run(Runtime& runtime, std::int64_t total, base::SamplePosition start) {
        base::SamplePosition position = start;
        std::size_t index = 0;
        std::int64_t remaining = total;
        while (remaining > 0) {
            Frames frames = kCut[index++ % kCut.size()];
            if (static_cast<std::int64_t>(frames) > remaining) {
                frames = static_cast<Frames>(remaining);
            }
            audio::View<float> view = in.view();
            for (Frames f = 0; f < frames; ++f) {
                view.data(0)[f] = ramp(0, 0, position + static_cast<base::SamplePosition>(f));
            }
            const audio::View<const float> inViews[] = {in.view().slice(0, frames)};
            const audio::View<float> outViews[] = {out.view().slice(0, frames)};
            ExecContext context;
            context.inputs = inViews;
            context.outputs = outViews;
            context.frames = frames;
            context.position = position;
            static_cast<void>(runtime.process(context));
            for (Frames f = 0; f < frames; ++f) {
                collected.push_back(out.view().data(0)[f]);
            }
            position += frames;
            remaining -= frames;
        }
    }
};

} // namespace

KEEL_TEST(graph_plan_swap_adopts_at_the_boundary_with_state_continuity) {
    const base::NonRealtime nrt;
    const NodeRegistry registry = testRegistry();
    const Patch patch = statefulPatch();

    // The uninterrupted reference.
    CompileResult reference = compile(patch, registry, setupFor(nrt, kMax));
    KEEL_REQUIRE(reference.ok());
    const std::vector<std::vector<float>> whole = render(*reference.plan, kMax, 600, kCut, ramp);

    Runtime runtime(nrt, 4);
    KEEL_REQUIRE(runtime.configure(setupFor(nrt, kMax)).ok());
    SwapRig rig;
    rig.run(runtime, 64, 0); // no plan yet: silence, no crash
    KEEL_CHECK_EQ(rig.collected[10], 0.0f);
    rig.collected.clear();

    KEEL_REQUIRE(runtime.setPatch(patch, registry).ok());
    KEEL_CHECK(runtime.swap().hasPending());
    rig.run(runtime, 200, 0);
    KEEL_CHECK_EQ(runtime.swap().adoptions(), 1u);
    KEEL_CHECK_FALSE(runtime.swap().hasPending());

    // Edit: add a meter branch; the delay, look-ahead, ring and line carry over.
    Patch edited = patch;
    const std::uint32_t meter = edited.addNode(4, "meter", "m");
    edited.connect(PortRef::of(1, 0), PortRef::of(meter, 0));
    KEEL_REQUIRE(runtime.setPatch(edited, registry).ok());
    KEEL_CHECK_EQ(runtime.swap().retiredCount(), 0u);
    rig.run(runtime, 400, 200);
    KEEL_CHECK_EQ(runtime.swap().adoptions(), 2u);
    KEEL_CHECK_EQ(runtime.swap().stateAdoptions(), 2u);
    KEEL_CHECK(rig.collected == whole[0]);
    KEEL_CHECK(runtime.describeActive().find("'m' (meter)") != std::string::npos);

    // The retired plan is reclaimable now that the adopting generation has finished.
    KEEL_CHECK_EQ(runtime.swap().retiredCount(), 1u);
    KEEL_CHECK_EQ(runtime.reclaim(), 1u);
    KEEL_CHECK_EQ(runtime.swap().retiredCount(), 0u);

    // A compile failure keeps the active plan and reports diagnostics.
    Patch broken = patch;
    broken.addNode(9, "no-such-kind");
    KEEL_CHECK_FALSE(runtime.setPatch(broken, registry).ok());
    KEEL_CHECK_FALSE(runtime.diagnostics().empty());
    KEEL_CHECK_FALSE(runtime.swap().hasPending());
    KEEL_CHECK_EQ(runtime.latency(), 11u);
    runtime.drain();
    KEEL_CHECK(runtime.swap().active() == nullptr);
}

KEEL_TEST(graph_plan_swap_handles_superseded_pending_and_full_retire_lanes) {
    const base::NonRealtime nrt;
    const NodeRegistry registry = testRegistry();
    const Patch patch = statefulPatch();
    const Setup setup = setupFor(nrt, kMax);
    const auto make = [&]() {
        CompileResult result = compile(patch, registry, setup);
        KEEL_ASSERT(result.ok());
        return std::move(result.plan);
    };

    PlanSwap swap(nrt, 1);
    KEEL_CHECK(swap.beginBlock() == nullptr);
    swap.endBlock();

    // Two publishes before an adoption: the first comes back.
    std::unique_ptr<Plan> first = make();
    Plan* firstRaw = first.get();
    KEEL_CHECK(swap.publish(std::move(first)) == nullptr);
    std::unique_ptr<Plan> returned = swap.publish(make());
    KEEL_CHECK(returned.get() == firstRaw);
    returned.reset();

    Plan* a = swap.beginBlock();
    KEEL_CHECK(a != nullptr);
    swap.endBlock();
    KEEL_CHECK_EQ(swap.adoptions(), 1u);

    // Adopt a second plan: the first goes to the retire lane.
    KEEL_CHECK(swap.publish(make()) == nullptr);
    Plan* b = swap.beginBlock();
    KEEL_CHECK(b != nullptr && b != a);
    KEEL_CHECK_EQ(swap.retiredCount(), 1u);
    // Not reclaimable before this generation finishes: the retired plan was read for state adoption.
    KEEL_CHECK_EQ(swap.reclaim(), 0u);
    swap.endBlock();

    // Without reclamation the retire lane fills (its capacity is rounded up by the queue); once it
    // is full an adoption is skipped and counted, and the pending plan waits.
    Plan* current = b;
    std::uint32_t adoptedUntilFull = 0;
    for (int attempt = 0; attempt < 32 && swap.skippedAdoptions() == 0; ++attempt) {
        KEEL_CHECK(swap.publish(make()) == nullptr);
        Plan* next = swap.beginBlock();
        swap.endBlock();
        if (next != current) {
            ++adoptedUntilFull;
            current = next;
        }
    }
    KEEL_CHECK_EQ(swap.skippedAdoptions(), 1u);
    KEEL_CHECK(swap.hasPending());
    KEEL_CHECK(adoptedUntilFull >= 1u);
    KEEL_CHECK_EQ(swap.retiredCount(), adoptedUntilFull + 1u);

    // Control reclaims, then the next boundary adopts the waiting plan.
    KEEL_CHECK_EQ(swap.reclaim(), adoptedUntilFull + 1u);
    Plan* c = swap.beginBlock();
    KEEL_CHECK(c != nullptr && c != current);
    swap.endBlock();
    KEEL_CHECK_EQ(swap.adoptions(), adoptedUntilFull + 3u);
    KEEL_CHECK_EQ(swap.retiredCount(), 1u);
    KEEL_CHECK_EQ(swap.reclaim(), 1u);

    // The realtime entry points allocate nothing.
    KEEL_CHECK(swap.publish(make()) == nullptr);
    KEEL_CHECK_REALTIME_SAFE("beginBlock with adoption, endBlock", [&]() noexcept {
        static_cast<void>(swap.beginBlock());
        swap.endBlock();
    });
    KEEL_CHECK_EQ(swap.adoptions(), adoptedUntilFull + 4u);
    swap.drain();
    KEEL_CHECK(swap.active() == nullptr);
    KEEL_CHECK_EQ(swap.retiredCount(), 0u);
}
