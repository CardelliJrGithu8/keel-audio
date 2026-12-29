#pragma once

#include "../common/block_plans.hpp"

#include <keel/audio/buffer.hpp>
#include <keel/audio/view.hpp>
#include <keel/base/roles.hpp>
#include <keel/base/rt_guard.hpp>
#include <keel/base/thread.hpp>
#include <keel/graph/builtin_nodes.hpp>
#include <keel/graph/compiler.hpp>
#include <keel/graph/node.hpp>
#include <keel/graph/patch.hpp>
#include <keel/graph/plan.hpp>
#include <keel/graph/runtime.hpp>
#include <keel/params/lane.hpp>
#include <keel/rt/scope.hpp>
#include <keel/rt/task_set.hpp>
#include <keel/rt/worker_pool.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <format>
#include <memory>
#include <span>
#include <string>
#include <vector>

// Graph-node conformance template (docs/REALTIME_SAFETY.md RS-5, RS-9, RS-12, RS-12b, RS-16;
// ADR-0008). A test describes one node kind registered in a NodeRegistry and calls
// runNodeConformance(ctx, node, run). The template builds a patch around the kind and runs it
// through graph::Runtime, the product-facing entry point, so plan compilation, adoption, the task
// partition and the executor are all in the path:
//
//   graph inputs (one per input port of the kind, a deterministic signal per port and channel)
//     -> `copies` parallel chains, each `stages` nodes of the kind in series (distinct identities
//        and configurations), optionally each chain inside its own oversample group
//     -> one graph output per output port of every chain's last node
//
// Several chains make the plan parallelisable, so worker counts matter. Checks:
//
//   1. realtime safety: adoption of a first plan, blocks, adoption of an edited plan with state
//      adoption, parallel blocks on a worker pool and Runtime::reset() under
//      KEEL_CHECK_REALTIME_SAFE, and no allocation in Guarded builds;
//   2. block-partition independence: the standard plans (single frames, maximum blocks, primes, a
//      seeded random plan, zero-frame calls) render bit-identical outputs, serially;
//   3. worker counts: serial and 1, 2 and 4 workers render bit-identical outputs, with parallel
//      blocks actually run and none abandoned;
//   4. state continuity (claimed): an edited patch that keeps every identity (an extra node placed
//      first, so every index moves) published mid-render renders what the unedited patch renders;
//   5. reset determinism: a runtime dirtied with another signal and reset renders what a fresh one
//      renders.

namespace keel::conformance {

/// The node kind under test and the patch built around it.
struct NodeUnderTest {
    const char* kind = "";
    const char* label = "";
    /// The configuration of stage `stage` of chain `copy`; null for an empty configuration.
    graph::NodeConfig (*config)(std::uint32_t copy, std::uint32_t stage) = nullptr;
    /// Registers kinds beyond the built-ins (null when the kind is built in).
    void (*registerKinds)(graph::NodeRegistry& registry) = nullptr;
    std::uint32_t channels = 2;   ///< channels of every graph port
    std::uint32_t copies = 4;     ///< parallel chains, at least 2
    std::uint32_t stages = 1;     ///< nodes per chain in series (kinds with one input and one output)
    std::uint32_t oversample = 0; ///< 2 or 4 puts every chain in an oversample group of its own
    std::uint32_t groupTaps = 0;  ///< half-band taps of the groups (0: the default)
    /// A configuration parameter bound to parameter 0, fed a per-frame lane that is a function of
    /// the absolute position (not inside groups, whose lanes are block-constant by declaration).
    const char* laneParameter = nullptr;
    /// The kind claims its signal state survives a plan swap that keeps its identity.
    bool stateContinuity = true;
};

/// A deadline no scheduler delay reaches, for a check whose subject is results rather than timing:
/// the audio thread's budget and the workers' barrier both get it, since either one passing
/// abandons a block (docs/TESTING.md, executor suites under load).
inline constexpr std::uint64_t kNoSchedulerDelayReaches = 60'000'000'000;

/// How much is rendered.
struct NodeRun {
    double sampleRate = 48000.0;
    graph::Frames maxFrames = 64;
    std::uint64_t totalFrames = 2048;
    std::uint64_t seed = 0x6EA9u;
    std::uint64_t budgetNanos = kNoSchedulerDelayReaches; ///< per parallel block; check 3 expects none abandoned
};

/// Parameter 0 per frame from the absolute position: a triangle between 0.25 and 1.0 over 1 000
/// frames, so every block plan reads the same value at every frame. Filled on the audio thread
/// before each block; read by whichever thread runs a node.
class PositionLanes final : public graph::LaneSource {
public:
    explicit PositionLanes(graph::Frames maxFrames) : values_(maxFrames, 0.0f) {}

    void fill(base::SamplePosition position, graph::Frames frames) noexcept {
        for (graph::Frames f = 0; f < frames && f < values_.size(); ++f) {
            const auto phase = static_cast<float>((position + static_cast<base::SamplePosition>(f)) % 1000) / 1000.0f;
            values_[f] = 0.25f + 0.75f * (phase < 0.5f ? 2.0f * phase : 2.0f - 2.0f * phase);
        }
    }
    [[nodiscard]] params::Lane lane(std::uint32_t param, graph::Frames frames) const noexcept override {
        if (param != 0 || frames > values_.size()) {
            return params::Lane::constant(0.0f, frames);
        }
        return params::Lane::samples(std::span<const float>(values_.data(), frames));
    }

private:
    std::vector<float> values_;
};

/// The kind's port counts, from an instance made with the first chain's configuration.
struct NodePorts {
    std::uint32_t inputs = 0;
    std::uint32_t outputs = 0;
    bool created = false;
};

[[nodiscard]] inline graph::NodeConfig nodeConfig(const NodeUnderTest& node, std::uint32_t copy, std::uint32_t stage) {
    graph::NodeConfig config = node.config != nullptr ? node.config(copy, stage) : graph::NodeConfig{};
    if (node.laneParameter != nullptr) {
        config.params[node.laneParameter] = 0;
    }
    return config;
}

[[nodiscard]] inline NodePorts nodePorts(const NodeUnderTest& node, const graph::NodeRegistry& registry) {
    NodePorts ports;
    const std::unique_ptr<graph::Node> instance = registry.create(node.kind, nodeConfig(node, 0, 0));
    if (instance != nullptr) {
        ports.inputs = static_cast<std::uint32_t>(instance->info().inputs.size());
        ports.outputs = static_cast<std::uint32_t>(instance->info().outputs.size());
        ports.created = true;
    }
    return ports;
}

[[nodiscard]] inline graph::NodeRegistry nodeRegistry(const NodeUnderTest& node) {
    graph::NodeRegistry registry;
    graph::registerBuiltinNodes(registry);
    if (node.registerKinds != nullptr) {
        node.registerKinds(registry);
    }
    return registry;
}

/// The conformance patch. `edited` places a "pass" node of a new identity first, fed by graph input
/// 0 with its output unconnected: every node index moves, every identity stays.
[[nodiscard]] inline graph::Patch nodePatch(const NodeUnderTest& node, const NodePorts& ports, bool edited) {
    using graph::PortRef;
    graph::Patch patch;
    for (std::uint32_t p = 0; p < ports.inputs; ++p) {
        patch.addInput(std::format("in{}", p), node.channels);
    }
    for (std::uint32_t k = 0; k < node.copies; ++k) {
        for (std::uint32_t q = 0; q < ports.outputs; ++q) {
            patch.addOutput(std::format("copy{}.out{}", k, q), node.channels);
        }
    }
    if (edited) {
        const std::uint32_t extra = patch.addNode(0xE0000, "pass", "edit");
        patch.connect(PortRef::graphInput(0), PortRef::of(extra, 0));
    }
    for (std::uint32_t k = 0; k < node.copies; ++k) {
        std::vector<std::uint32_t> members;
        for (std::uint32_t s = 0; s < node.stages; ++s) {
            const graph::NodeIdentity identity = 1 + k * 64 + s;
            const std::uint32_t index =
                patch.addNode(identity, node.kind, std::format("copy{}.stage{}", k, s), nodeConfig(node, k, s));
            if (s == 0) {
                for (std::uint32_t p = 0; p < ports.inputs; ++p) {
                    patch.connect(PortRef::graphInput(p), PortRef::of(index, p));
                }
            } else {
                patch.connect(PortRef::of(members.back(), 0), PortRef::of(index, 0));
            }
            members.push_back(index);
        }
        for (std::uint32_t q = 0; q < ports.outputs; ++q) {
            patch.connect(PortRef::of(members.back(), q), PortRef::graphOutput(k * ports.outputs + q));
        }
        if (node.oversample > 1) {
            patch.addGroup(0x100000 + k, node.oversample, members, node.groupTaps);
        }
    }
    return patch;
}

/// The signal on graph input `port`, channel `channel`, at an absolute frame.
[[nodiscard]] inline float nodeInputSample(std::uint32_t port, std::uint32_t channel, std::uint64_t frame) noexcept {
    return static_cast<float>(0.8 * conformanceSignal(port * 8 + channel, frame, 0.0071 + 0.003 * port));
}

/// How a render runs besides its block plan.
struct NodeRenderOptions {
    std::uint32_t workers = 0;      ///< 0: serial (no worker source)
    std::uint64_t swapAt = 0;       ///< publish the edited patch at the first boundary at or after this frame (0: never)
    std::uint64_t dirtyFrames = 0;  ///< first render this many frames of another signal, then Runtime::reset()
};

/// One render: every graph output, port after port and channel after channel, and what the runtime
/// counted.
struct NodeRender {
    std::uint64_t frames = 0;
    std::vector<float> audio;
    rt::Executor::Stats stats{};
    std::uint64_t stalledBlocks = 0;
    std::uint64_t adoptions = 0;
    std::uint64_t stateAdoptions = 0;
    std::string planSummary; ///< the first line of Plan::describe() for the first plan
    std::string error;       ///< set when the patch did not compile or the pool did not start
};

/// Renders `frames` frames of the conformance patch through a fresh graph::Runtime.
[[nodiscard]] inline NodeRender renderNodePatch(const base::NonRealtime& nrt, const NodeUnderTest& node,
                                                const NodeRun& run, std::uint64_t frames, const BlockPlan& plan,
                                                const NodeRenderOptions& options = {}) {
    NodeRender result;
    result.frames = frames;
    const graph::NodeRegistry registry = nodeRegistry(node);
    const NodePorts ports = nodePorts(node, registry);
    if (!ports.created) {
        result.error = std::format("the registry does not create '{}'", node.kind);
        return result;
    }
    const graph::Patch patch = nodePatch(node, ports, false);
    const graph::Patch edited = nodePatch(node, ports, true);
    graph::Setup setup;
    setup.sampleRate = run.sampleRate;
    setup.maxFrames = run.maxFrames;
    setup.nrt = &nrt;
    {
        graph::CompileResult compiled = graph::compile(patch, registry, setup);
        if (!compiled.ok()) {
            result.error = "the patch does not compile:";
            for (const std::string& line : compiled.diagnostics) {
                result.error += " " + line;
            }
            return result;
        }
        const std::string description = compiled.plan->describe();
        result.planSummary = description.substr(0, description.find('\n'));
    }
    graph::Runtime runtime(nrt);
    if (!runtime.configure(setup).ok() || !runtime.setPatch(patch, registry).ok()) {
        result.error = "the runtime refused the patch";
        return result;
    }
    rt::WorkerPool pool(nrt);
    if (options.workers > 0) {
        rt::WorkerPool::Config config;
        config.workers = options.workers;
        config.priority = base::ThreadPriority::High;
        config.requireRealtime = false;
        config.barrierNanos = kNoSchedulerDelayReaches; // and NodeRun::budgetNanos: load abandons nothing
        if (!pool.start(nrt, config).ok()) {
            result.error = std::format("a pool of {} workers did not start", options.workers);
            return result;
        }
    }
    rt::RealtimeThreadContext context(nrt, rt::RealtimeThreadContext::Config{});
    std::vector<audio::Buffer<float>> inputs;
    std::vector<audio::Buffer<float>> outputs;
    for (std::uint32_t p = 0; p < ports.inputs; ++p) {
        inputs.emplace_back(nrt, node.channels, run.maxFrames);
    }
    const std::uint32_t outputPorts = node.copies * ports.outputs;
    for (std::uint32_t p = 0; p < outputPorts; ++p) {
        outputs.emplace_back(nrt, node.channels, run.maxFrames);
    }
    std::vector<audio::View<const float>> inViews(inputs.size());
    std::vector<audio::View<float>> outViews(outputs.size());
    PositionLanes lanes(run.maxFrames);
    result.audio.assign(std::size_t{outputPorts} * node.channels * frames, 0.0f);

    // One block at `position`: the signal read `offset` frames further on, written to `audio` at `cursor`.
    const auto block = [&](graph::Frames count, base::SamplePosition position, std::uint64_t offset, bool keep,
                           std::uint64_t cursor) {
        for (std::uint32_t p = 0; p < ports.inputs; ++p) {
            for (std::uint32_t c = 0; c < node.channels; ++c) {
                float* data = inputs[p].view().data(c);
                for (graph::Frames f = 0; f < count; ++f) {
                    data[f] = nodeInputSample(p, c, static_cast<std::uint64_t>(position) + f + offset);
                }
            }
            inViews[p] = inputs[p].constView().slice(0, count);
        }
        for (std::uint32_t p = 0; p < outputPorts; ++p) {
            outViews[p] = outputs[p].view().slice(0, count);
        }
        lanes.fill(position, count);
        {
            rt::RealtimeScope scope(context);
            graph::ExecContext exec;
            exec.inputs = inViews;
            exec.outputs = outViews;
            exec.frames = count;
            exec.position = position;
            exec.rt = &scope.token();
            exec.workers = options.workers > 0 ? &pool : nullptr;
            exec.budgetNanos = run.budgetNanos;
            exec.lanes = node.laneParameter != nullptr ? &lanes : nullptr;
            static_cast<void>(runtime.process(exec));
        }
        if (keep) {
            for (std::uint32_t p = 0; p < outputPorts; ++p) {
                for (std::uint32_t c = 0; c < node.channels; ++c) {
                    const float* data = outputs[p].view().data(c);
                    for (graph::Frames f = 0; f < count; ++f) {
                        result.audio[(std::size_t{p} * node.channels + c) * frames + cursor + f] = data[f];
                    }
                }
            }
        }
    };

    for (std::uint64_t dirty = 0; dirty < options.dirtyFrames;) {
        const auto count = static_cast<graph::Frames>(
            options.dirtyFrames - dirty < run.maxFrames ? options.dirtyFrames - dirty : run.maxFrames);
        block(count, static_cast<base::SamplePosition>(dirty), 104729, false, 0);
        dirty += count;
    }
    if (options.dirtyFrames > 0) {
        rt::RealtimeScope scope(context);
        runtime.reset();
    }
    bool swapped = false;
    std::uint64_t cursor = 0;
    std::size_t index = 0;
    while (cursor < frames && !plan.sizes.empty()) {
        if (options.swapAt > 0 && !swapped && cursor >= options.swapAt) {
            swapped = true;
            if (!runtime.setPatch(edited, registry).ok()) {
                result.error = "the runtime refused the edited patch";
                break;
            }
        }
        std::uint64_t size = plan.sizes[index++ % plan.sizes.size()];
        size = size < frames - cursor ? size : frames - cursor;
        size = size < run.maxFrames ? size : run.maxFrames;
        block(static_cast<graph::Frames>(size), static_cast<base::SamplePosition>(cursor), 0, true, cursor);
        cursor += size;
    }
    result.stats = runtime.executor().stats();
    result.stalledBlocks = runtime.stalledBlocks();
    result.adoptions = runtime.swap().adoptions();
    result.stateAdoptions = runtime.swap().stateAdoptions();
    if (options.workers > 0) {
        pool.stop(nrt);
    }
    return result;
}

/// Empty when both renders hold the same bits, else the first difference.
[[nodiscard]] inline std::string compareNodeRenders(const NodeRender& reference, const NodeRender& other,
                                                    std::uint32_t channels) {
    if (!reference.error.empty() || !other.error.empty()) {
        return reference.error.empty() ? other.error : reference.error;
    }
    const std::size_t sample = firstDifferentBits(reference.audio, other.audio);
    if (sample == reference.audio.size() && reference.audio.size() == other.audio.size()) {
        return {};
    }
    if (sample >= reference.audio.size() || sample >= other.audio.size()) {
        return std::format("render sizes differ: {} and {} samples", reference.audio.size(), other.audio.size());
    }
    const std::uint64_t frames = reference.frames == 0 ? 1 : reference.frames;
    const std::uint64_t lane = sample / frames;
    return std::format("output port {} channel {} frame {}: {} (0x{:08x}) against {} (0x{:08x})", lane / channels,
                       lane % channels, sample % frames, other.audio[sample],
                       std::bit_cast<std::uint32_t>(other.audio[sample]), reference.audio[sample],
                       std::bit_cast<std::uint32_t>(reference.audio[sample]));
}

/// What the renders held, for the summary line.
struct NodeEvidence {
    std::string planSummary;
    std::size_t plans = 0;
    std::size_t outputSamples = 0;
    std::size_t nonZeroOutputs = 0;
    std::uint64_t parallelBlocks[3] = {0, 0, 0}; ///< for 1, 2 and 4 workers
    std::uint64_t blocks[3] = {0, 0, 0};         ///< blocks the executor ran, for 1, 2 and 4 workers
    std::uint64_t stateAdoptions = 0;
};

inline void reportNodeDifference(keel::testing::Context& ctx, const NodeUnderTest& node, const char* check,
                                 const BlockPlan& plan, const std::string& difference, const char* file, int line) {
    if (difference.empty()) {
        ctx.pass();
    } else {
        ctx.fail(std::format("{}: {}, block plan '{}' {}: {}", node.label, check, plan.name, describeSizes(plan.sizes),
                             difference),
                 file, line);
    }
}

/// 1. Adoption of a first plan and serial blocks; then adoption of the edited plan with state
/// adoption, parallel blocks on two workers, Runtime::reset() and a last block; no guard report and
/// no allocation on any thread while each probe runs.
inline void checkNodeRealtimeSafety(keel::testing::Context& ctx, const base::NonRealtime& nrt,
                                    const NodeUnderTest& node, const NodeRun& run) {
    const graph::NodeRegistry registry = nodeRegistry(node);
    const NodePorts ports = nodePorts(node, registry);
    KEEL_REQUIRE(ports.created);
    graph::Setup setup;
    setup.sampleRate = run.sampleRate;
    setup.maxFrames = run.maxFrames;
    setup.nrt = &nrt;
    graph::Runtime runtime(nrt);
    const bool configured = runtime.configure(setup).ok() && runtime.setPatch(nodePatch(node, ports, false), registry).ok();
    KEEL_REQUIRE(configured);
    rt::WorkerPool pool(nrt);
    rt::WorkerPool::Config config;
    config.workers = 2;
    config.priority = base::ThreadPriority::High;
    config.requireRealtime = false;
    const bool started = pool.start(nrt, config).ok();
    KEEL_REQUIRE(started);
    rt::RealtimeThreadContext context(nrt, rt::RealtimeThreadContext::Config{});
    std::vector<audio::Buffer<float>> inputs;
    std::vector<audio::Buffer<float>> outputs;
    std::vector<audio::View<const float>> inViews;
    std::vector<audio::View<float>> outViews;
    for (std::uint32_t p = 0; p < ports.inputs; ++p) {
        inputs.emplace_back(nrt, node.channels, run.maxFrames);
        for (std::uint32_t c = 0; c < node.channels; ++c) {
            for (graph::Frames f = 0; f < run.maxFrames; ++f) {
                inputs.back().view().data(c)[f] = nodeInputSample(p, c, f);
            }
        }
    }
    for (std::uint32_t p = 0; p < node.copies * ports.outputs; ++p) {
        outputs.emplace_back(nrt, node.channels, run.maxFrames);
    }
    for (const audio::Buffer<float>& buffer : inputs) {
        inViews.push_back(buffer.constView());
    }
    for (audio::Buffer<float>& buffer : outputs) {
        outViews.push_back(buffer.view());
    }
    PositionLanes lanes(run.maxFrames);
    lanes.fill(0, run.maxFrames);
    const graph::Frames maxFrames = run.maxFrames;
    const auto blocks = [&](bool parallel, base::SamplePosition position, int count) noexcept {
        for (int b = 0; b < count; ++b) {
            rt::RealtimeScope scope(context);
            graph::ExecContext exec;
            exec.inputs = inViews;
            exec.outputs = outViews;
            exec.frames = maxFrames;
            exec.position = position + b * static_cast<base::SamplePosition>(maxFrames);
            exec.rt = &scope.token();
            exec.workers = parallel ? &pool : nullptr;
            exec.budgetNanos = run.budgetNanos;
            exec.lanes = node.laneParameter != nullptr ? &lanes : nullptr;
            static_cast<void>(runtime.process(exec));
        }
    };
    std::uint64_t allocations = 0;
    const auto adoptAndRun = [&]() noexcept {
        const std::uint64_t before = base::guard::allocationCount();
        blocks(false, 0, 3);
        allocations = base::guard::allocationCount() - before;
    };
    KEEL_CHECK_REALTIME_SAFE(node.label, adoptAndRun);
    KEEL_CHECK_EQ(allocations, std::uint64_t{0});

    const bool published = runtime.setPatch(nodePatch(node, ports, true), registry).ok();
    KEEL_REQUIRE(published);
    const auto adoptRunInParallelAndReset = [&]() noexcept {
        const std::uint64_t before = base::guard::allocationCount();
        const auto frames = static_cast<base::SamplePosition>(maxFrames);
        blocks(false, 3 * frames, 1);
        blocks(true, 4 * frames, 4);
        {
            rt::RealtimeScope scope(context);
            runtime.reset();
        }
        blocks(true, 8 * frames, 1);
        allocations = base::guard::allocationCount() - before;
    };
    KEEL_CHECK_REALTIME_SAFE(node.label, adoptRunInParallelAndReset);
    KEEL_CHECK_EQ(allocations, std::uint64_t{0});
    KEEL_CHECK_EQ(runtime.swap().adoptions(), std::uint64_t{2});
    KEEL_CHECK(runtime.executor().stats().parallelBlocks > 0);
    pool.stop(nrt);
}

/// 2. The standard block plans against single frames, serially.
inline void checkNodePartitionIndependence(keel::testing::Context& ctx, const base::NonRealtime& nrt,
                                           const NodeUnderTest& node, const NodeRun& run, NodeEvidence& evidence) {
    const std::vector<BlockPlan> plans = standardBlockPlans(run.maxFrames, run.seed);
    const NodeRender reference = renderNodePatch(nrt, node, run, run.totalFrames, plans[0]);
    if (!reference.error.empty()) {
        KEEL_FAIL(std::format("{}: {}", node.label, reference.error));
        return;
    }
    evidence.plans = plans.size();
    evidence.planSummary = reference.planSummary;
    evidence.outputSamples = reference.audio.size();
    for (const float sample : reference.audio) {
        evidence.nonZeroOutputs += std::isfinite(sample) && sample != 0.0f ? 1u : 0u;
    }
    KEEL_CHECK(evidence.nonZeroOutputs > 0);
    for (std::size_t p = 1; p < plans.size(); ++p) {
        const NodeRender other = renderNodePatch(nrt, node, run, run.totalFrames, plans[p]);
        reportNodeDifference(ctx, node, "block-partition independence", plans[p],
                             compareNodeRenders(reference, other, node.channels), __FILE__, __LINE__);
    }
}

/// 3. Serial against 1, 2 and 4 workers under the seeded random plan. Parallel blocks must have run
/// (a render that fell back to serial throughout would make the comparison vacuous) and none may be
/// abandoned (an abandoned block is emitted silent). A block the pool was not ready for runs serially
/// inside the executor, which is legitimate and counted. Both of the executor's deadlines, the
/// budget and the pool's barrier, are out of a scheduler's reach, so an abandoned block here is a
/// fault and not the test thread starved by load.
inline void checkNodeWorkerCounts(keel::testing::Context& ctx, const base::NonRealtime& nrt,
                                  const NodeUnderTest& node, const NodeRun& run, NodeEvidence& evidence) {
    const std::vector<BlockPlan> plans = standardBlockPlans(run.maxFrames, run.seed);
    const BlockPlan& plan = plans[7];
    const NodeRender serial = renderNodePatch(nrt, node, run, run.totalFrames, plan);
    const std::uint32_t workerCounts[3] = {1, 2, 4};
    for (std::size_t i = 0; i < 3; ++i) {
        NodeRenderOptions options;
        options.workers = workerCounts[i];
        const NodeRender parallel = renderNodePatch(nrt, node, run, run.totalFrames, plan, options);
        const std::string difference = compareNodeRenders(serial, parallel, node.channels);
        reportNodeDifference(ctx, node, std::format("{} worker(s)", workerCounts[i]).c_str(), plan,
                             difference.empty() ? difference
                                                : std::format("{} ({} parallel, {} abandoned, {} skipped blocks)",
                                                              difference, parallel.stats.parallelBlocks,
                                                              parallel.stats.abandonedBlocks,
                                                              parallel.stats.skippedBlocks),
                             __FILE__, __LINE__);
        evidence.parallelBlocks[i] = parallel.stats.parallelBlocks;
        evidence.blocks[i] = parallel.stats.blocks;
        KEEL_CHECK(parallel.stats.parallelBlocks > 0);
        KEEL_CHECK_EQ(parallel.stats.abandonedBlocks, std::uint64_t{0});
    }
}

/// 4. The edited patch (every identity kept, every index moved) published a third of the way in.
inline void checkNodeStateContinuity(keel::testing::Context& ctx, const base::NonRealtime& nrt,
                                     const NodeUnderTest& node, const NodeRun& run, NodeEvidence& evidence) {
    const std::vector<BlockPlan> plans = standardBlockPlans(run.maxFrames, run.seed);
    const BlockPlan& plan = plans[7];
    const NodeRender unswapped = renderNodePatch(nrt, node, run, run.totalFrames, plan);
    NodeRenderOptions options;
    options.swapAt = run.totalFrames / 3;
    const NodeRender swapped = renderNodePatch(nrt, node, run, run.totalFrames, plan, options);
    reportNodeDifference(ctx, node, "state continuity across a plan swap", plan,
                         compareNodeRenders(unswapped, swapped, node.channels), __FILE__, __LINE__);
    KEEL_CHECK_EQ(swapped.adoptions, std::uint64_t{2});
    evidence.stateAdoptions = swapped.stateAdoptions;
}

/// 5. A runtime dirtied with another signal and reset renders what a fresh runtime renders.
inline void checkNodeResetDeterminism(keel::testing::Context& ctx, const base::NonRealtime& nrt,
                                      const NodeUnderTest& node, const NodeRun& run) {
    const std::vector<BlockPlan> plans = standardBlockPlans(run.maxFrames, run.seed);
    const BlockPlan& plan = plans[7];
    const NodeRender fresh = renderNodePatch(nrt, node, run, run.totalFrames, plan);
    NodeRenderOptions options;
    options.dirtyFrames = run.totalFrames / 2 + 13;
    const NodeRender reset = renderNodePatch(nrt, node, run, run.totalFrames, plan, options);
    reportNodeDifference(ctx, node, "reset determinism", plan, compareNodeRenders(fresh, reset, node.channels),
                         __FILE__, __LINE__);
}

/// Runs every check the node kind claims. Prints one line naming the checks and what they saw.
inline void runNodeConformance(keel::testing::Context& ctx, const NodeUnderTest& node, const NodeRun& run = {}) {
    const base::NonRealtime nrt;
    KEEL_REQUIRE(node.copies >= 2);
    KEEL_REQUIRE(node.laneParameter == nullptr || node.oversample < 2);
    NodeEvidence evidence;
    checkNodeRealtimeSafety(ctx, nrt, node, run);
    checkNodePartitionIndependence(ctx, nrt, node, run, evidence);
    checkNodeWorkerCounts(ctx, nrt, node, run, evidence);
    if (node.stateContinuity) {
        checkNodeStateContinuity(ctx, nrt, node, run, evidence);
    }
    checkNodeResetDeterminism(ctx, nrt, node, run);
    std::printf("    %s: realtime, %zu block plans over %llu frames (%zu of %zu output samples non-zero), 1/2/4 "
                "workers (parallel blocks %llu/%llu, %llu/%llu, %llu/%llu)%s, reset\n      %s\n",
                node.label, evidence.plans, static_cast<unsigned long long>(run.totalFrames), evidence.nonZeroOutputs,
                evidence.outputSamples, static_cast<unsigned long long>(evidence.parallelBlocks[0]),
                static_cast<unsigned long long>(evidence.blocks[0]),
                static_cast<unsigned long long>(evidence.parallelBlocks[1]),
                static_cast<unsigned long long>(evidence.blocks[1]),
                static_cast<unsigned long long>(evidence.parallelBlocks[2]),
                static_cast<unsigned long long>(evidence.blocks[2]),
                node.stateContinuity
                    ? std::format(", state continuity ({} nodes adopted state)", evidence.stateAdoptions).c_str()
                    : "",
                evidence.planSummary.c_str());
}

} // namespace keel::conformance
