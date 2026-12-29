// Parallel execution of plans (docs/MULTICORE.md): the task partition and its levels, output
// bit-identical to serial for every worker count, buffers never shared between tasks of one
// level, a stalled worker costing the block and deferring adoption, serial blocks whole after an
// abandoned job, a retired plan kept while a worker still holds it, and realtime safety.

#include "test_nodes.hpp"

#include <keel/base/clock.hpp>
#include <keel/base/thread.hpp>
#include <keel/graph/builtin_nodes.hpp>
#include <keel/graph/runtime.hpp>
#include <keel/rt/scope.hpp>
#include <keel/rt/wake.hpp>
#include <keel/rt/testing/controlled_worker.hpp>
#include <keel/rt/worker_pool.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace keel;
using namespace keel::graph;
using namespace keel::graph::testing;

namespace {

constexpr Frames kMax = 128;

/// A deadline no scheduler delay reaches, for a test whose subject is results rather than timing:
/// the audio thread's budget and the workers' barrier both get it, since either one passing
/// abandons a block (docs/TESTING.md, executor suites under load).
constexpr std::uint64_t kNoSchedulerDelayReaches = 60'000'000'000;

/// `chains` independent chains of `length` gain nodes (not in place: each gain here is a
/// separate node with a distinct config so the graph is wide), summed into one output.
Patch widePatch(std::uint32_t chains, std::uint32_t length, const char* kind = "gain") {
    Patch patch;
    patch.addInput("in", 2);
    patch.addOutput("out", 2);
    std::uint32_t identity = 1;
    for (std::uint32_t c = 0; c < chains; ++c) {
        PortRef previous = PortRef::graphInput(0);
        for (std::uint32_t i = 0; i < length; ++i) {
            NodeConfig config;
            config.values["gain"] = 0.5 + 0.01 * static_cast<double>(c * length + i);
            config.values["frames"] = 3 + c;
            const std::uint32_t node = patch.addNode(identity++, kind, "", config);
            patch.connect(previous, PortRef::of(node, 0));
            previous = PortRef::of(node, 0);
        }
        patch.connect(previous, PortRef::graphOutput(0));
    }
    return patch;
}

NodeRegistry builtinRegistry() {
    NodeRegistry registry;
    registerBuiltinNodes(registry);
    return registry;
}

/// A node that stalls inside process() until released, when told to. Node configs carry
/// numbers only, so the test hands the control over through a file-scope pointer.
struct StallControl {
    std::atomic<bool> stall{false};
    std::atomic<bool> release{false};
    std::atomic<bool> entered{false}; ///< a worker is inside the stall
    std::atomic<std::uint32_t> stalls{0};
};

StallControl* gStall = nullptr;

class StallNode final : public Node {
public:
    explicit StallNode(const NodeConfig&) : control_(gStall), info_{"stall", std::span<const PortSpec>(kInPort), std::span<const PortSpec>(kOutPort), false} {}
    [[nodiscard]] const NodeInfo& info() const noexcept override { return info_; }
    [[nodiscard]] base::Status prepare(const NodeSetup&) override { return base::Status::success(); }
    void process(NodeContext& context) noexcept override {
        audio::copy(context.outputs[0], context.inputs[0]);
        const bool onWorker = base::currentThreadId() != audioThread_.load(std::memory_order_acquire);
        if (control_ != nullptr && onWorker && control_->stall.load(std::memory_order_acquire)) {
            control_->stalls.fetch_add(1, std::memory_order_acq_rel);
            control_->entered.store(true, std::memory_order_release);
            while (!control_->release.load(std::memory_order_acquire)) {
                rt::spinPause();
            }
        }
    }

    static std::atomic<base::ThreadId> audioThread_;

private:
    StallControl* control_;
    NodeInfo info_;
};

std::atomic<base::ThreadId> StallNode::audioThread_{0};

/// A pass-through whose destruction is counted: it tells when a plan was deleted.
std::atomic<std::uint32_t> gWitnessesDestroyed{0};

class WitnessNode final : public Node {
public:
    explicit WitnessNode(const NodeConfig&) : info_{"witness", std::span<const PortSpec>(kInPort), std::span<const PortSpec>(kOutPort), false} {}
    ~WitnessNode() override { gWitnessesDestroyed.fetch_add(1, std::memory_order_acq_rel); }
    [[nodiscard]] const NodeInfo& info() const noexcept override { return info_; }
    [[nodiscard]] base::Status prepare(const NodeSetup&) override { return base::Status::success(); }
    void process(NodeContext& context) noexcept override { audio::copy(context.outputs[0], context.inputs[0]); }

private:
    NodeInfo info_;
};

/// Two branches, `first` and a unity gain, summed: 0.25 in gives 0.5 out.
Patch twoBranches(const char* first) {
    Patch patch;
    patch.addInput("in", 1);
    patch.addOutput("out", 1);
    const std::uint32_t a = patch.addNode(1, first, "a");
    const std::uint32_t b = patch.addNode(2, "gain", "b", valueConfig("gain", 1.0));
    for (const std::uint32_t node : {a, b}) {
        patch.connect(PortRef::graphInput(0), PortRef::of(node, 0));
        patch.connect(PortRef::of(node, 0), PortRef::graphOutput(0));
    }
    return patch;
}

/// A node output with two consumers that are not of one level (the review's second pass,
/// 2026-11-12). `a` feeds `c1`, which also needs `q` and `qq` and so sits levels further down, and
/// `f`, one level down; `c1` is emitted before `f`. Along the emission order `a`'s buffer is dead
/// when `f` comes, so `f`, a sum, ran in place on it - and in a parallel block, which runs level by
/// level, `c1` then read `f`'s output where it meant `a`'s. `h` comes after `f` and needs a buffer
/// of its own (its first input is the graph's, which is never shared): the buffer `a` gave back must
/// not be handed to it while `c1` has still to read it.
Patch fanOutAcrossLevels() {
    Patch patch;
    patch.addInput("in", 2);
    patch.addOutput("out", 2);
    const std::uint32_t a = patch.addNode(1, "gain", "a", valueConfig("gain", 0.5));
    const std::uint32_t p = patch.addNode(2, "gain", "p", valueConfig("gain", 0.9));
    const std::uint32_t q = patch.addNode(3, "gain", "q", valueConfig("gain", 0.7));
    const std::uint32_t q2 = patch.addNode(4, "gain", "q2", valueConfig("gain", 0.3));
    const std::uint32_t qq = patch.addNode(8, "gain", "qq", valueConfig("gain", 1.1));
    const std::uint32_t c1 = patch.addNode(5, "sum", "c1", valueConfig("inputs", 2.0));
    const std::uint32_t s = patch.addNode(6, "gain", "s", valueConfig("gain", 0.2));
    const std::uint32_t f = patch.addNode(7, "sum", "f", valueConfig("inputs", 2.0));
    const std::uint32_t h = patch.addNode(9, "sum", "h", valueConfig("inputs", 2.0));
    for (const std::uint32_t node : {a, p, s, h}) {
        patch.connect(PortRef::graphInput(0), PortRef::of(node, 0));
    }
    patch.connect(PortRef::of(p, 0), PortRef::of(q, 0));
    patch.connect(PortRef::of(p, 0), PortRef::of(q2, 0));
    patch.connect(PortRef::of(q, 0), PortRef::of(qq, 0));
    patch.connect(PortRef::of(a, 0), PortRef::of(c1, 0));
    patch.connect(PortRef::of(qq, 0), PortRef::of(c1, 1));
    patch.connect(PortRef::of(a, 0), PortRef::of(f, 0));
    patch.connect(PortRef::of(s, 0), PortRef::of(f, 1));
    patch.connect(PortRef::of(f, 0), PortRef::of(h, 1));
    for (const std::uint32_t node : {c1, h, q2}) {
        patch.connect(PortRef::of(node, 0), PortRef::graphOutput(0));
    }
    return patch;
}

/// The plain fan-out: one node's output into two gains, which are two tasks of one level.
Patch fanOutOfOneLevel() {
    Patch patch;
    patch.addInput("in", 2);
    patch.addOutput("out", 2);
    const std::uint32_t source = patch.addNode(1, "gain", "source", valueConfig("gain", 0.8));
    const std::uint32_t ga = patch.addNode(2, "gain", "ga", valueConfig("gain", 0.5));
    const std::uint32_t gb = patch.addNode(3, "gain", "gb", valueConfig("gain", 2.0));
    patch.connect(PortRef::graphInput(0), PortRef::of(source, 0));
    for (const std::uint32_t node : {ga, gb}) {
        patch.connect(PortRef::of(source, 0), PortRef::of(node, 0));
        patch.connect(PortRef::of(node, 0), PortRef::graphOutput(0));
    }
    return patch;
}

/// One block of 64 frames of 0.25 through `runtime`; the output starts as `sentinel`.
struct OneBlock {
    audio::Buffer<float> in;
    audio::Buffer<float> out;
    audio::View<const float> inViews[1];
    audio::View<float> outViews[1];
    ExecContext exec;

    explicit OneBlock(const base::NonRealtime& nrt) : in(nrt, 1, 64), out(nrt, 1, 64), inViews{in.view()}, outViews{out.view()} {
        audio::fill(in.view(), 0.25f);
        exec.inputs = inViews;
        exec.outputs = outViews;
        exec.frames = 64;
        exec.budgetNanos = 2'000'000;
    }
    void run(Runtime& runtime, rt::RealtimeThreadContext& context, rt::WorkerSource* workers, float sentinel = 123.0f) {
        audio::fill(out.view(), sentinel);
        rt::RealtimeScope scope(context);
        exec.rt = &scope.token();
        exec.workers = workers;
        static_cast<void>(runtime.process(exec));
        exec.position += 64;
    }
    [[nodiscard]] float sample(Frames frame) const noexcept { return out.view().data(0)[frame]; }
};

/// Renders `blocks` blocks of `frames` through a Runtime with an optional worker source, one
/// realtime scope per block, and returns channel 0 of the output concatenated. The budget is out of
/// a scheduler's reach; a test of abandonment runs its abandoned blocks with a budget of its own.
std::vector<float> renderRuntime(Runtime& runtime, rt::RealtimeThreadContext& context, rt::WorkerSource* workers, Frames frames,
                                 std::uint32_t blocks, std::uint32_t channels = 2) {
    const base::NonRealtime nrt;
    audio::Buffer<float> in(nrt, channels, frames);
    audio::Buffer<float> out(nrt, channels, frames);
    std::vector<float> collected;
    collected.reserve(static_cast<std::size_t>(frames) * blocks);
    base::SamplePosition position = 0;
    for (std::uint32_t b = 0; b < blocks; ++b) {
        for (std::uint32_t c = 0; c < channels; ++c) {
            for (Frames f = 0; f < frames; ++f) {
                in.view().data(c)[f] = 0.001f * static_cast<float>((position + f) % 997) - 0.4f;
            }
        }
        const audio::View<const float> inViews[] = {in.view()};
        const audio::View<float> outViews[] = {out.view()};
        {
            rt::RealtimeScope scope(context);
            ExecContext exec;
            exec.inputs = inViews;
            exec.outputs = outViews;
            exec.frames = frames;
            exec.position = position;
            exec.rt = &scope.token();
            exec.workers = workers;
            exec.budgetNanos = kNoSchedulerDelayReaches;
            static_cast<void>(runtime.process(exec));
        }
        for (Frames f = 0; f < frames; ++f) {
            collected.push_back(out.view().data(0)[f]);
        }
        position += frames;
    }
    return collected;
}

} // namespace

KEEL_TEST(graph_parallel_partition_makes_chains_tasks_with_levels) {
    const base::NonRealtime nrt;
    const NodeRegistry registry = builtinRegistry();
    const Setup setup = setupFor(nrt, kMax);
    // Four chains of three gains: one task per chain and the epilogue, two levels.
    CompileResult wide = compile(widePatch(4, 3), registry, setup);
    KEEL_REQUIRE(wide.ok());
    KEEL_CHECK_EQ(wide.plan->taskCount(), 5u);
    KEEL_CHECK_EQ(wide.plan->taskSet().levelCount(), 2u);
    KEEL_CHECK_EQ(wide.plan->taskSet().levelSize(0), 4u);
    KEEL_CHECK_EQ(wide.plan->taskSet().levelSize(1), 1u);
    KEEL_CHECK(wide.plan->parallelisable());
    KEEL_CHECK_EQ(wide.plan->taskOfNode(0), wide.plan->taskOfNode(2)); // one chain, one task
    KEEL_CHECK(wide.plan->taskOfNode(0) != wide.plan->taskOfNode(3));
    KEEL_CHECK(wide.plan->describe().find("5 tasks in 2 levels (parallelisable)") != std::string::npos);
    // A single chain is one task plus the epilogue: nothing to parallelise.
    CompileResult chain = compile(widePatch(1, 6), registry, setup);
    KEEL_REQUIRE(chain.ok());
    KEEL_CHECK_EQ(chain.plan->taskCount(), 2u);
    KEEL_CHECK(!chain.plan->parallelisable());
    // A fan-out then fan-in: source, three branches, a sum node, output: levels source /
    // branches / sum / epilogue.
    Patch diamond;
    diamond.addInput("in", 1);
    diamond.addOutput("out", 1);
    const std::uint32_t source = diamond.addNode(1, "gain", "src", valueConfig("gain", 0.5));
    diamond.connect(PortRef::graphInput(0), PortRef::of(source, 0));
    const std::uint32_t sum = diamond.addNode(2, "gain", "sum", valueConfig("gain", 1.0));
    for (std::uint32_t b = 0; b < 3; ++b) {
        const std::uint32_t branch = diamond.addNode(10 + b, "delay", "b", valueConfig("frames", 2 + b));
        diamond.connect(PortRef::of(source, 0), PortRef::of(branch, 0));
        diamond.connect(PortRef::of(branch, 0), PortRef::of(sum, 0));
    }
    diamond.connect(PortRef::of(sum, 0), PortRef::graphOutput(0));
    CompileResult d = compile(diamond, registry, setup);
    KEEL_REQUIRE(d.ok());
    KEEL_CHECK_EQ(d.plan->taskCount(), 6u);
    KEEL_CHECK_EQ(d.plan->taskSet().levelCount(), 4u);
    KEEL_CHECK_EQ(d.plan->taskSet().levelSize(1), 3u);
}

KEEL_TEST(graph_parallel_output_is_bit_identical_for_every_worker_count) {
    const base::NonRealtime nrt;
    const NodeRegistry registry = builtinRegistry();
    rt::RealtimeThreadContext context(nrt, rt::RealtimeThreadContext::Config{});
    // Eight chains of gains and delays whose intermediates would share buffers under plain
    // liveness: a race would show as a difference from the serial render.
    const Patch patch = widePatch(8, 6, "delay");
    std::vector<float> reference;
    for (const std::uint32_t workers : {0u, 1u, 2u, 4u, 7u}) {
        Runtime runtime(nrt);
        KEEL_REQUIRE(runtime.configure(setupFor(nrt, kMax)).ok());
        KEEL_REQUIRE(runtime.setPatch(patch, registry).ok());
        rt::WorkerPool pool(nrt);
        if (workers > 0) {
            rt::WorkerPool::Config config;
            config.workers = workers;
            config.priority = base::ThreadPriority::High;
            config.requireRealtime = false;
            // Deadlines no scheduler delay reaches, on both sides (renderRuntime's budget and this
            // barrier), so that no block can be abandoned: this test is about results, and
            // abandonment has tests of its own below (graph_serial_blocks_run_whole_after_an_abandoned_job
            // imposes one through a controlled worker). A 50 ms budget and the default 500 ms
            // barrier left it the convolver's exposure: the test's own normal-priority thread,
            // starved past either deadline, abandons a block. The budget also bounds the audio
            // thread's wait for the workers to leave, and each of the 40 blocks is dispatched only
            // if they have.
            config.barrierNanos = kNoSchedulerDelayReaches;
            KEEL_REQUIRE(pool.start(nrt, config).ok());
        }
        const std::vector<float> rendered = renderRuntime(runtime, context, workers > 0 ? &pool : nullptr, kMax, 40);
        if (workers == 0) {
            reference = rendered;
            KEEL_CHECK(std::fabs(reference[5000]) > 1e-6f);
            KEEL_CHECK_EQ(runtime.executor().stats().parallelBlocks, std::uint64_t{0});
        } else {
            KEEL_CHECK(rendered == reference);
            KEEL_CHECK_EQ(runtime.executor().stats().parallelBlocks, std::uint64_t{40});
            KEEL_CHECK_EQ(runtime.executor().stats().abandonedBlocks, std::uint64_t{0});
            pool.stop(nrt);
        }
    }
    // Execution::Serial ignores the workers.
    Runtime serial(nrt);
    KEEL_REQUIRE(serial.configure(setupFor(nrt, kMax)).ok());
    KEEL_REQUIRE(serial.setPatch(patch, registry).ok());
    serial.setExecution(Runtime::Execution::Serial);
    rt::WorkerPool pool(nrt);
    rt::WorkerPool::Config config;
    config.workers = 2;
    config.priority = base::ThreadPriority::High;
    config.requireRealtime = false;
    KEEL_REQUIRE(pool.start(nrt, config).ok());
    KEEL_CHECK(renderRuntime(serial, context, &pool, kMax, 8) == std::vector<float>(reference.begin(), reference.begin() + 8 * kMax));
    KEEL_CHECK_EQ(serial.executor().stats().blocks, std::uint64_t{0});
    pool.stop(nrt);
}

KEEL_TEST(graph_parallel_a_node_output_with_two_consumers_is_read_by_both_before_it_is_reused) {
    // The compiler decided which buffer a node may write over from the order it emits nodes in. That
    // is a serial order. A parallel block runs level by level, where the last consumer emitted need
    // not be the last to run, and two consumers of one level run at once (found by reading,
    // 2026-11-12; no parallel test had a node output with two consumers - they all fanned out from
    // the graph's input, which is never shared). Both patches must render with workers what they
    // render without, bit for bit. The first is wrong on every parallel block without the rule; the
    // second is a race, which this may or may not lose, and the compiler test counts its buffers.
    const base::NonRealtime nrt;
    const NodeRegistry registry = builtinRegistry();
    rt::RealtimeThreadContext context(nrt, rt::RealtimeThreadContext::Config{});
    int which = 0;
    for (const Patch& patch : {fanOutAcrossLevels(), fanOutOfOneLevel()}) {
        std::vector<float> reference;
        for (const std::uint32_t workers : {0u, 1u, 2u, 4u}) {
            Runtime runtime(nrt);
            KEEL_REQUIRE(runtime.configure(setupFor(nrt, kMax)).ok());
            KEEL_REQUIRE(runtime.setPatch(patch, registry).ok());
            rt::WorkerPool pool(nrt);
            if (workers > 0) {
                rt::WorkerPool::Config config;
                config.workers = workers;
                config.priority = base::ThreadPriority::High;
                config.requireRealtime = false;
                config.barrierNanos = kNoSchedulerDelayReaches;
                KEEL_REQUIRE(pool.start(nrt, config).ok());
            }
            const std::vector<float> rendered = renderRuntime(runtime, context, workers > 0 ? &pool : nullptr, kMax, 20);
            if (workers == 0) {
                reference = rendered;
                KEEL_CHECK(std::fabs(reference[1000]) > 1e-6f);
            } else {
                std::size_t different = 0;
                for (std::size_t i = 0; i < rendered.size() && i < reference.size(); ++i) {
                    different += rendered[i] != reference[i] ? 1u : 0u;
                }
                KEEL_CHECK_EQ(rendered.size(), reference.size());
                KEEL_CHECK_EQ(different, std::size_t{0});
                KEEL_CHECK_EQ(runtime.executor().stats().parallelBlocks, std::uint64_t{20});
                if (different != 0) {
                    std::printf("    patch %d with %u worker(s): %zu of %zu samples differ from the serial render\n", which, workers, different,
                                rendered.size());
                }
                pool.stop(nrt);
            }
        }
        ++which;
    }
}

KEEL_TEST(graph_parallel_stalled_worker_costs_the_block_and_defers_adoption) {
    const base::NonRealtime nrt;
    NodeRegistry registry = builtinRegistry();
    registry.add("stall", [](const NodeConfig& c) -> std::unique_ptr<Node> { return std::make_unique<StallNode>(c); });
    rt::RealtimeThreadContext context(nrt, rt::RealtimeThreadContext::Config{});
    StallControl control;
    gStall = &control;
    // Two branches: a stalling node and a gain, summed. The stall node's task can land on the
    // worker or the audio thread; the stall is only armed on the worker.
    Patch patch;
    patch.addInput("in", 1);
    patch.addOutput("out", 1);
    const std::uint32_t stall = patch.addNode(1, "stall", "s");
    const std::uint32_t gain = patch.addNode(2, "gain", "g", valueConfig("gain", 0.5));
    patch.connect(PortRef::graphInput(0), PortRef::of(stall, 0));
    patch.connect(PortRef::graphInput(0), PortRef::of(gain, 0));
    patch.connect(PortRef::of(stall, 0), PortRef::graphOutput(0));
    patch.connect(PortRef::of(gain, 0), PortRef::graphOutput(0));
    Runtime runtime(nrt);
    KEEL_REQUIRE(runtime.configure(setupFor(nrt, kMax)).ok());
    KEEL_REQUIRE(runtime.setPatch(patch, registry).ok());
    runtime.executor().setCoolDownBlocks(1);
    rt::WorkerPool pool(nrt);
    rt::WorkerPool::Config config;
    config.workers = 1;
    config.priority = base::ThreadPriority::High;
    config.requireRealtime = false;
    KEEL_REQUIRE(pool.start(nrt, config).ok());
    const std::vector<float> warm = renderRuntime(runtime, context, &pool, kMax, 4);
    KEEL_CHECK(std::fabs(warm[200]) > 1e-6f);
    StallNode::audioThread_.store(base::currentThreadId(), std::memory_order_release);
    // Arm the stall: within a few blocks the worker takes the stall node's task and holds it.
    control.stall.store(true, std::memory_order_release);
    std::uint64_t abandoned = 0;
    std::vector<float> silent;
    for (int attempt = 0; attempt < 2000 && abandoned == 0; ++attempt) {
        audio::Buffer<float> in(nrt, 1, kMax);
        audio::Buffer<float> out(nrt, 1, kMax);
        audio::fill(in.view(), 0.25f);
        audio::fill(out.view(), 1.0f);
        const audio::View<const float> inViews[] = {in.view()};
        const audio::View<float> outViews[] = {out.view()};
        {
            rt::RealtimeScope scope(context);
            ExecContext exec;
            exec.inputs = inViews;
            exec.outputs = outViews;
            exec.frames = kMax;
            exec.position = static_cast<base::SamplePosition>(attempt) * kMax;
            exec.rt = &scope.token();
            exec.workers = &pool;
            exec.budgetNanos = 2'000'000;
            static_cast<void>(runtime.process(exec));
        }
        abandoned = runtime.executor().stats().abandonedBlocks;
        if (abandoned != 0) {
            silent.assign(out.view().data(0), out.view().data(0) + kMax);
        }
    }
    if (abandoned == 0) {
        control.release.store(true, std::memory_order_release);
        pool.stop(nrt);
        KEEL_SKIP("the worker never took the stalling task on this run");
        return;
    }
    KEEL_CHECK_EQ(abandoned, std::uint64_t{1});
    for (const float v : silent) {
        KEEL_CHECK(v == 0.0f); // the abandoned block is silent
    }
    // Publish a new plan: it is not adopted while the old job holds the worker; blocks are silent.
    KEEL_REQUIRE(runtime.setPatch(patch, registry).ok());
    const std::uint64_t adoptionsBefore = runtime.swap().adoptions();
    {
        audio::Buffer<float> in(nrt, 1, kMax);
        audio::Buffer<float> out(nrt, 1, kMax);
        audio::fill(in.view(), 0.25f);
        audio::fill(out.view(), 1.0f);
        const audio::View<const float> inViews[] = {in.view()};
        const audio::View<float> outViews[] = {out.view()};
        rt::RealtimeScope scope(context);
        ExecContext exec;
        exec.inputs = inViews;
        exec.outputs = outViews;
        exec.frames = kMax;
        exec.position = 0;
        exec.rt = &scope.token();
        exec.workers = &pool;
        exec.budgetNanos = 2'000'000;
        const bool ran = runtime.process(exec);
        KEEL_CHECK(!ran);
        KEEL_CHECK(out.view().data(0)[10] == 0.0f);
    }
    KEEL_CHECK_EQ(runtime.stalledBlocks(), std::uint64_t{1});
    KEEL_CHECK_EQ(runtime.swap().adoptions(), adoptionsBefore);
    KEEL_CHECK(runtime.swap().hasPending());
    // Release the worker: the job finishes, the pending plan is adopted, sound returns.
    control.stall.store(false, std::memory_order_release);
    control.release.store(true, std::memory_order_release);
    const std::uint64_t waitStart = base::monotonicNanos();
    while (runtime.swap().active()->taskSet().busy() && base::monotonicNanos() - waitStart < 2'000'000'000) {
        base::sleepMillis(nrt, 1);
    }
    const std::vector<float> after = renderRuntime(runtime, context, &pool, kMax, 4);
    KEEL_CHECK_EQ(runtime.swap().adoptions(), adoptionsBefore + 1);
    KEEL_CHECK(std::fabs(after[3 * kMax + 50]) > 1e-6f);
    pool.stop(nrt);
}

KEEL_TEST(graph_serial_blocks_run_whole_after_an_abandoned_job) {
    // A block abandoned on a worker leaves the plan's task set cancelled. A later block with no
    // workers (the source withdrawn, or Execution::Serial) runs the plan on the audio thread
    // alone; it starts a job of its own, else every step would find the stale cancellation and
    // the outputs would keep whatever the host left in them.
    const base::NonRealtime nrt;
    NodeRegistry registry = builtinRegistry();
    registry.add("stall", [](const NodeConfig& c) -> std::unique_ptr<Node> { return std::make_unique<StallNode>(c); });
    rt::RealtimeThreadContext context(nrt, rt::RealtimeThreadContext::Config{});
    StallControl control;
    gStall = &control;
    Runtime runtime(nrt);
    KEEL_REQUIRE(runtime.configure(setupFor(nrt, 64)).ok());
    KEEL_REQUIRE(runtime.setPatch(twoBranches("stall"), registry).ok());
    StallNode::audioThread_.store(base::currentThreadId(), std::memory_order_release);
    control.stall.store(true, std::memory_order_release);
    // The worker holds the stalling task before the audio thread claims; the audio thread runs
    // the gain, waits 2 ms at the barrier and abandons the block.
    rt::testing::ControlledWorker::Gates gates;
    gates.beforeDispatchReturns = &control.entered;
    rt::testing::ControlledWorker worker(nrt, gates);
    OneBlock block(nrt);
    block.run(runtime, context, &worker);
    KEEL_REQUIRE(!worker.gateFailed());
    KEEL_CHECK_EQ(runtime.executor().stats().abandonedBlocks, std::uint64_t{1});
    KEEL_CHECK_EQ(block.sample(0), 0.0f); // the abandoned block is silent
    control.release.store(true, std::memory_order_release);
    worker.join();
    KEEL_CHECK(!worker.completed());
    KEEL_CHECK(!runtime.swap().active()->taskSet().referenced());
    KEEL_CHECK(runtime.swap().active()->taskSet().abandoned()); // the cancellation stands until the next job
    // Serial blocks: the source withdrawn, then Execution::Serial with a source offered.
    control.stall.store(false, std::memory_order_release);
    for (int i = 0; i < 3; ++i) {
        if (i == 2) {
            runtime.setExecution(Runtime::Execution::Serial);
        }
        block.run(runtime, context, i == 2 ? &worker : nullptr);
        KEEL_CHECK_EQ(block.sample(0), 0.5f);
        KEEL_CHECK_EQ(block.sample(63), 0.5f);
    }
    KEEL_CHECK_EQ(runtime.stalledBlocks(), std::uint64_t{0});
    KEEL_CHECK(!runtime.swap().active()->taskSet().abandoned());
    // And parallel again on a fresh pool.
    runtime.setExecution(Runtime::Execution::Parallel);
    runtime.executor().setCoolDownBlocks(0);
    rt::WorkerPool pool(nrt);
    rt::WorkerPool::Config config;
    config.workers = 1;
    config.priority = base::ThreadPriority::High;
    config.requireRealtime = false;
    KEEL_REQUIRE(pool.start(nrt, config).ok());
    block.exec.budgetNanos = 50'000'000;
    block.run(runtime, context, &pool);
    KEEL_CHECK_EQ(block.sample(10), 0.5f);
    KEEL_CHECK(runtime.executor().stats().parallelBlocks >= 1);
    pool.stop(nrt);
}

KEEL_TEST(graph_a_retired_plan_waits_for_the_worker_that_holds_it) {
    // The pool's worker is parked (by the probe, as a scheduler might) after taking the plan's
    // task set and before entering it; the audio thread completes the job alone. A new plan is
    // then adopted, retiring the old one: reclaim() leaves the old plan in the lane until the
    // worker has left it, and the pool hands the worker nothing else meanwhile.
    struct Probe {
        std::atomic<rt::TaskSet*> held{nullptr};
        std::atomic<bool> release{false};
        std::atomic<bool> timedOut{false};
        static bool beforeRun(void* context, rt::TaskSet& set, std::uint32_t) noexcept {
            auto* self = static_cast<Probe*>(context);
            self->held.store(&set, std::memory_order_release);
            if (!rt::testing::waitFor(self->release, 10'000'000'000)) {
                self->timedOut.store(true, std::memory_order_release);
            }
            return true;
        }
    } probe;
    const base::NonRealtime nrt;
    NodeRegistry registry = builtinRegistry();
    registry.add("witness", [](const NodeConfig& c) -> std::unique_ptr<Node> { return std::make_unique<WitnessNode>(c); });
    rt::RealtimeThreadContext context(nrt, rt::RealtimeThreadContext::Config{});
    Runtime runtime(nrt);
    KEEL_REQUIRE(runtime.configure(setupFor(nrt, 64)).ok());
    const Patch patch = twoBranches("witness");
    KEEL_REQUIRE(runtime.setPatch(patch, registry).ok());
    rt::WorkerPool pool(nrt);
    rt::WorkerPool::Config config;
    config.workers = 1;
    config.priority = base::ThreadPriority::High;
    config.requireRealtime = false;
    config.beforeRun = &Probe::beforeRun;
    config.beforeRunContext = &probe;
    KEEL_REQUIRE(pool.start(nrt, config).ok());
    OneBlock block(nrt);
    block.exec.budgetNanos = 5'000'000;
    for (int attempt = 0; attempt < 50 && probe.held.load(std::memory_order_acquire) == nullptr; ++attempt) {
        block.run(runtime, context, &pool);
        base::sleepMillis(nrt, 1);
    }
    const Plan* old = runtime.swap().active();
    KEEL_REQUIRE(old != nullptr && probe.held.load() == &old->taskSet());
    KEEL_CHECK_EQ(block.sample(0), 0.5f); // the audio thread ran the job alone
    KEEL_CHECK(!old->taskSet().busy());
    KEEL_CHECK_EQ(old->taskSet().holders(), 1u);
    KEEL_CHECK(!old->releasable());
    // A new plan: adopted at the next block, retiring the held one; the block runs serially
    // because the pool refuses while its worker is out.
    KEEL_REQUIRE(runtime.setPatch(patch, registry).ok());
    const std::uint64_t adoptions = runtime.swap().adoptions();
    const std::uint32_t destroyed = gWitnessesDestroyed.load();
    const std::uint64_t notReady = runtime.executor().stats().notReady;
    block.run(runtime, context, &pool);
    KEEL_CHECK_EQ(block.sample(0), 0.5f);
    KEEL_CHECK_EQ(runtime.swap().adoptions(), adoptions + 1);
    KEEL_CHECK(runtime.swap().active() != old);
    KEEL_CHECK_EQ(runtime.executor().stats().notReady, notReady + 1);
    KEEL_CHECK_EQ(runtime.swap().retiredCount(), 1u);
    KEEL_CHECK_EQ(runtime.reclaim(), 0u); // the old plan is held
    KEEL_CHECK_EQ(gWitnessesDestroyed.load(), destroyed);
    KEEL_CHECK_EQ(runtime.swap().retiredCount(), 1u);
    // The worker resumes, walks the finished job, leaves: the plan goes.
    probe.release.store(true, std::memory_order_release);
    const std::uint64_t waitStart = base::monotonicNanos();
    while (!old->releasable() && base::monotonicNanos() - waitStart < 2'000'000'000) {
        base::sleepMillis(nrt, 1);
    }
    KEEL_CHECK(old->releasable());
    KEEL_CHECK_EQ(pool.outstanding(), 0u);
    KEEL_CHECK_EQ(runtime.reclaim(), 1u);
    KEEL_CHECK_EQ(gWitnessesDestroyed.load(), destroyed + 1);
    KEEL_CHECK_EQ(runtime.swap().retiredCount(), 0u);
    // The pool serves the new plan.
    block.exec.budgetNanos = 50'000'000;
    block.run(runtime, context, &pool);
    KEEL_CHECK_EQ(block.sample(0), 0.5f);
    KEEL_CHECK_EQ(pool.wakes(), std::uint64_t{2});
    pool.stop(nrt);
    KEEL_CHECK(!probe.timedOut.load());
}

KEEL_TEST(graph_parallel_block_is_realtime_safe) {
    const base::NonRealtime nrt;
    const NodeRegistry registry = builtinRegistry();
    rt::RealtimeThreadContext context(nrt, rt::RealtimeThreadContext::Config{});
    Runtime runtime(nrt);
    KEEL_REQUIRE(runtime.configure(setupFor(nrt, kMax)).ok());
    KEEL_REQUIRE(runtime.setPatch(widePatch(4, 4), registry).ok());
    rt::WorkerPool pool(nrt);
    rt::WorkerPool::Config config;
    config.workers = 2;
    config.priority = base::ThreadPriority::High;
    config.requireRealtime = false;
    // Both deadlines out of a scheduler's reach, as in the worker-count test: the subject is
    // realtime safety, and the last check needs all three blocks dispatched, which an abandoned
    // block (the cool-down after it runs serially) or a worker not back in time would prevent.
    config.barrierNanos = kNoSchedulerDelayReaches;
    KEEL_REQUIRE(pool.start(nrt, config).ok());
    audio::Buffer<float> in(nrt, 2, kMax);
    audio::Buffer<float> out(nrt, 2, kMax);
    audio::fill(in.view(), 0.25f);
    const audio::View<const float> inViews[] = {in.view()};
    const audio::View<float> outViews[] = {out.view()};
    static_cast<void>(renderRuntime(runtime, context, &pool, kMax, 2));
    KEEL_CHECK_REALTIME_SAFE("parallel plan block", [&]() noexcept {
        rt::RealtimeScope scope(context);
        ExecContext exec;
        exec.inputs = inViews;
        exec.outputs = outViews;
        exec.frames = kMax;
        exec.position = 4096;
        exec.rt = &scope.token();
        exec.workers = &pool;
        exec.budgetNanos = kNoSchedulerDelayReaches;
        static_cast<void>(runtime.process(exec));
    });
    KEEL_CHECK(runtime.executor().stats().parallelBlocks >= 3);
    pool.stop(nrt);
}
