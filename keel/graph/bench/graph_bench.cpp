// Per-node overhead of plan execution (chains of in-place gain nodes), compile time, and the
// cost of a swap (compile, publish, adopt with state adoption, reclaim).

#include <keel/audio/buffer.hpp>
#include <keel/audio/ops.hpp>
#include <keel/bench/bench.hpp>
#include <keel/graph/builtin_nodes.hpp>
#include <keel/graph/compiler.hpp>
#include <keel/graph/plan_swap.hpp>
#include <keel/rt/denormals.hpp>
#include <keel/graph/runtime.hpp>
#include <keel/rt/scope.hpp>
#include <keel/rt/worker_pool.hpp>

#include <memory>
#include <vector>

using namespace keel;
using namespace keel::graph;

namespace {

constexpr Frames kFrames = 512;
constexpr double kRate = 48000.0;

Patch chainPatch(std::uint32_t nodes, const char* kind = "gain") {
    Patch patch;
    patch.addInput("in", 2);
    patch.addOutput("out", 2);
    PortRef previous = PortRef::graphInput(0);
    for (std::uint32_t i = 0; i < nodes; ++i) {
        NodeConfig config;
        config.values["gain"] = 0.999;
        config.values["frames"] = 3;
        const std::uint32_t node = patch.addNode(i + 1, kind, "", config);
        patch.connect(previous, PortRef::of(node, 0));
        previous = PortRef::of(node, 0);
    }
    patch.connect(previous, PortRef::graphOutput(0));
    return patch;
}

struct Rig {
    base::NonRealtime nrt;
    NodeRegistry registry;
    Setup setup;
    audio::Buffer<float> in;
    audio::Buffer<float> out;
    audio::View<const float> inViews[1];
    audio::View<float> outViews[1];

    Rig() : in(nrt, 2, kFrames), out(nrt, 2, kFrames) {
        registerBuiltinNodes(registry);
        setup.sampleRate = kRate;
        setup.maxFrames = kFrames;
        setup.nrt = &nrt;
        audio::fill(in.view(), 0.25f);
        inViews[0] = in.view();
        outViews[0] = out.view();
    }

    ExecContext context(base::SamplePosition position) noexcept {
        ExecContext c;
        c.inputs = inViews;
        c.outputs = outViews;
        c.frames = kFrames;
        c.position = position;
        return c;
    }
};

void runChain(bench::State& state, std::uint32_t nodes, const char* kind) {
    rt::DenormalGuard denormals;
    Rig rig;
    CompileResult result = compile(chainPatch(nodes, kind), rig.registry, rig.setup);
    if (!result.ok()) {
        return;
    }
    Plan& plan = *result.plan;
    base::SamplePosition position = 0;
    state.setFrames(kFrames).setSampleRate(kRate).setItems(nodes);
    state.measure([&]() noexcept {
        ExecContext context = rig.context(position);
        plan.execute(context);
        position += kFrames;
        bench::doNotOptimize(rig.out.view().data(0)[kFrames - 1]);
    });
}

} // namespace

KEEL_BENCH(graph_chain_1000_pass_2x512) { runChain(state, 1000, "pass"); }
KEEL_BENCH(graph_chain_1_gain_2x512) { runChain(state, 1, "gain"); }
KEEL_BENCH(graph_chain_100_gains_2x512) { runChain(state, 100, "gain"); }
KEEL_BENCH(graph_chain_1000_gains_2x512) { runChain(state, 1000, "gain"); }
KEEL_BENCH(graph_chain_100_delays_2x512) { runChain(state, 100, "delay"); }

namespace {

void runShaper(bench::State& state, std::uint32_t factor) {
    rt::DenormalGuard denormals;
    Rig rig;
    Patch patch;
    patch.addInput("in", 2);
    patch.addOutput("out", 2);
    NodeConfig config;
    config.values["drive"] = 3.0;
    const std::uint32_t shape = patch.addNode(1, "shape", "shape", config);
    patch.connect(PortRef::graphInput(0), PortRef::of(shape, 0));
    patch.connect(PortRef::of(shape, 0), PortRef::graphOutput(0));
    if (factor > 1) {
        patch.addGroup(100, factor, {shape});
    }
    CompileResult result = compile(patch, rig.registry, rig.setup);
    if (!result.ok()) {
        return;
    }
    Plan& plan = *result.plan;
    base::SamplePosition position = 0;
    state.setFrames(kFrames).setSampleRate(kRate);
    state.measure([&]() noexcept {
        ExecContext context = rig.context(position);
        plan.execute(context);
        position += kFrames;
        bench::doNotOptimize(rig.out.view().data(0)[kFrames - 1]);
    });
}

} // namespace

KEEL_BENCH(graph_shaper_1x_2x512) { runShaper(state, 1); }
KEEL_BENCH(graph_shaper_oversampled_2x_2x512) { runShaper(state, 2); }
KEEL_BENCH(graph_shaper_oversampled_4x_2x512) { runShaper(state, 4); }

KEEL_BENCH(graph_compile_100_nodes) {
    Rig rig;
    const Patch patch = chainPatch(100);
    state.setItems(100);
    state.measure([&]() noexcept {
        CompileResult result = compile(patch, rig.registry, rig.setup);
        bench::doNotOptimize(result.plan->stepCount());
    });
}

KEEL_BENCH(graph_swap_100_delays_adopt_with_state) {
    rt::DenormalGuard denormals;
    Rig rig;
    const Patch patch = chainPatch(100, "delay");
    PlanSwap swap(rig.nrt, 4);
    CompileResult initial = compile(patch, rig.registry, rig.setup);
    if (!initial.ok()) {
        return;
    }
    static_cast<void>(swap.publish(std::move(initial.plan)));
    static_cast<void>(swap.beginBlock());
    swap.endBlock();
    state.setItems(100);
    state.measure([&]() noexcept {
        CompileResult next = compile(patch, rig.registry, rig.setup); // Control: compile and publish
        static_cast<void>(swap.publish(std::move(next.plan)));
        Plan* plan = swap.beginBlock(); // Realtime: adopt, 100 state blocks swapped
        swap.endBlock();
        static_cast<void>(swap.reclaim()); // Control: delete the retired plan
        bench::doNotOptimize(plan);
    });
}

KEEL_BENCH(graph_swap_begin_block_idle) {
    Rig rig;
    PlanSwap swap(rig.nrt, 4);
    CompileResult initial = compile(chainPatch(10), rig.registry, rig.setup);
    if (!initial.ok()) {
        return;
    }
    static_cast<void>(swap.publish(std::move(initial.plan)));
    state.measure([&]() noexcept {
        Plan* plan = swap.beginBlock();
        swap.endBlock();
        bench::doNotOptimize(plan);
    });
}

namespace {

/// `chains` chains of `length` delay nodes summed into the output: one task per chain.
Patch widePatch(std::uint32_t chains, std::uint32_t length) {
    Patch patch;
    patch.addInput("in", 2);
    patch.addOutput("out", 2);
    std::uint32_t identity = 1;
    for (std::uint32_t c = 0; c < chains; ++c) {
        PortRef previous = PortRef::graphInput(0);
        for (std::uint32_t i = 0; i < length; ++i) {
            NodeConfig config;
            config.values["frames"] = 3 + c;
            const std::uint32_t node = patch.addNode(identity++, "delay", "", config);
            patch.connect(previous, PortRef::of(node, 0));
            previous = PortRef::of(node, 0);
        }
        patch.connect(previous, PortRef::graphOutput(0));
    }
    return patch;
}

void runWide(bench::State& state, std::uint32_t workers, std::uint32_t chains, std::uint32_t length) {
    rt::DenormalGuard denormals;
    Rig rig;
    rt::RealtimeThreadContext context(rig.nrt, rt::RealtimeThreadContext::Config{});
    Runtime runtime(rig.nrt);
    if (!runtime.configure(rig.setup).ok() || !runtime.setPatch(widePatch(chains, length), rig.registry).ok()) {
        return;
    }
    rt::WorkerPool pool(rig.nrt);
    if (workers > 0) {
        rt::WorkerPool::Config config;
        config.workers = workers;
        config.requireRealtime = false;
        static_cast<void>(pool.start(rig.nrt, config));
    }
    base::SamplePosition position = 0;
    state.setFrames(kFrames).setSampleRate(kRate).setItems(chains * length);
    state.measure([&]() noexcept {
        rt::RealtimeScope scope(context);
        ExecContext c = rig.context(position);
        c.rt = &scope.token();
        c.workers = workers > 0 ? &pool : nullptr;
        c.budgetNanos = 10'000'000;
        static_cast<void>(runtime.process(c));
        position += kFrames;
        bench::doNotOptimize(rig.out.view().data(0)[kFrames - 1]);
    });
    if (workers > 0) {
        pool.stop(rig.nrt);
    }
}

} // namespace

KEEL_BENCH(graph_wide_8x32_delays_serial) { runWide(state, 0, 8, 32); }
KEEL_BENCH(graph_wide_8x32_delays_1_worker) { runWide(state, 1, 8, 32); }
KEEL_BENCH(graph_wide_8x32_delays_2_workers) { runWide(state, 2, 8, 32); }
KEEL_BENCH(graph_wide_8x32_delays_4_workers) { runWide(state, 4, 8, 32); }
KEEL_BENCH(graph_wide_8x32_delays_8_workers) { runWide(state, 8, 8, 32); }
KEEL_BENCH(graph_wide_32x8_delays_serial) { runWide(state, 0, 32, 8); }
KEEL_BENCH(graph_wide_32x8_delays_4_workers) { runWide(state, 4, 32, 8); }
KEEL_BENCH(graph_wide_32x8_delays_8_workers) { runWide(state, 8, 32, 8); }
