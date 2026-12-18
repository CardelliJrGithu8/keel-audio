#include <keel/graph/compiler.hpp>

#include <keel/base/assert.hpp>
#include <keel/graph/oversample_group.hpp>

#include <algorithm>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace keel::graph {

/// Gives compile() access to the plan's private storage.
struct PlanBuilder {
    Plan& plan;

    std::uint32_t addBuffer(const base::NonRealtime& nrt, std::uint32_t channels) {
        plan.buffers_.emplace_back(nrt, channels, plan.maxFrames_);
        return static_cast<std::uint32_t>(plan.buffers_.size() - 1);
    }
    std::uint32_t addSlot(std::uint32_t buffer, std::uint32_t channels, bool externalOutput) {
        plan.slotBuffer_.push_back(buffer);
        plan.slotChannels_.push_back(channels);
        plan.slotIsOutput_.push_back(externalOutput);
        return static_cast<std::uint32_t>(plan.slotBuffer_.size() - 1);
    }
    std::uint32_t step(Step step) {
        plan.steps_.push_back(step);
        return static_cast<std::uint32_t>(plan.steps_.size() - 1);
    }
};

namespace {

constexpr std::uint32_t kNone = Plan::kNone;

[[nodiscard]] std::uint32_t nextPowerOfTwo(std::uint64_t value) noexcept {
    std::uint64_t n = 16;
    while (n < value) {
        n <<= 1;
    }
    return static_cast<std::uint32_t>(n);
}

struct NodeWork {
    std::unique_ptr<Node> instance;
    std::vector<std::uint32_t> inputChannels;
    std::vector<std::uint32_t> outputChannels;
    std::vector<std::uint32_t> outputSlots;
    std::vector<std::vector<std::uint32_t>> producers; ///< per input port: connection indices (non-feedback and feedback)
    Frames inLatency = 0;
    Frames outLatency = 0;
    bool scheduled = false;
};

struct SlotState {
    std::uint32_t buffer = kNone;
    std::uint32_t channels = 0;
    std::int32_t refs = 0;
    bool external = false;
    /// Every task that writes or reads the slot, once each, with its level: the producer, and each
    /// consumer when it lets the slot go. Liveness is counted along the order nodes are emitted in,
    /// which is one serial order; a parallel block runs level by level, and the last consumer
    /// emitted need not be the last to run. These are what say who may still be reading.
    std::vector<std::pair<std::uint32_t, std::uint32_t>> touched;
};

/// A buffer given back: reusable by the one task that touched it, or by a task of a later level
/// than every task that did. `task` is kNone when more than one task touched it.
struct FreeBuffer {
    std::uint32_t buffer = kNone;
    std::uint32_t task = 0;
    std::uint32_t level = 0;
};

} // namespace

namespace detail {

class CompilerBuild {
public:
    CompilerBuild(const Patch& patch, const NodeRegistry& registry, const Setup& setup, CompileResult& result,
                  const std::vector<LoweredGroup>& groups)
        : patch_(patch), registry_(registry), setup_(setup), result_(result), groups_(groups), plan_(std::make_unique<Plan>()),
          builder_{*plan_} {}

    void run() {
        plan_->sampleRate_ = setup_.sampleRate;
        plan_->maxFrames_ = setup_.maxFrames;
        if (setup_.nrt == nullptr || setup_.maxFrames == 0 || !(setup_.sampleRate > 0.0)) {
            fail("setup: sample rate, maximum frames and the NonRealtime token are required");
            return;
        }
        if (!instantiate() || !validateConnections() || !checkCycles() || !resolveChannels() || !schedule()) {
            return;
        }
        propagateLatency();
        if (!prepareNodes() || !partition() || !emit()) {
            return;
        }
        finish();
        result_.plan = std::move(plan_);
    }

private:
    template <class... Parts>
    void fail(Parts&&... parts) {
        std::ostringstream s;
        (s << ... << parts);
        result_.diagnostics.push_back(s.str());
    }

    [[nodiscard]] std::string nodeLabel(std::uint32_t index) const {
        return "node '" + patch_.nodes[index].name + "' (" + patch_.nodes[index].kind + ")";
    }

    bool instantiate() {
        const std::size_t n = patch_.nodes.size();
        work_.resize(n);
        for (std::uint32_t i = 0; i < n; ++i) {
            const PatchNode& desc = patch_.nodes[i];
            if (desc.kind == GroupNode::kKind) {
                const auto g = static_cast<std::size_t>(desc.config.value("group", -1.0));
                if (g >= groups_.size()) {
                    fail(nodeLabel(i), ": malformed oversample group reference");
                    continue;
                }
                work_[i].instance = std::make_unique<GroupNode>(groups_[g], registry_);
            } else {
                const NodeFactory factory = registry_.find(desc.kind);
                if (factory == nullptr) {
                    fail(nodeLabel(i), ": unknown node kind");
                    continue;
                }
                work_[i].instance = factory(desc.config);
            }
            if (work_[i].instance == nullptr) {
                fail(nodeLabel(i), ": the factory returned no node");
                continue;
            }
            const NodeInfo& info = work_[i].instance->info();
            work_[i].inputChannels.assign(info.inputs.size(), 0);
            work_[i].outputChannels.assign(info.outputs.size(), 0);
            work_[i].producers.resize(info.inputs.size());
            for (std::uint32_t j = 0; j < i; ++j) {
                if (desc.identity != 0 && patch_.nodes[j].identity == desc.identity) {
                    fail(nodeLabel(i), ": identity ", desc.identity, " is also used by ", nodeLabel(j));
                }
            }
        }
        return result_.diagnostics.empty();
    }

    bool validateConnections() {
        outputProducers_.assign(patch_.outputs.size(), {});
        for (std::uint32_t k = 0; k < patch_.connections.size(); ++k) {
            const Connection& c = patch_.connections[k];
            bool valid = true;
            switch (c.from.endpoint) {
            case Endpoint::GraphInput:
                if (c.from.port >= patch_.inputs.size()) {
                    fail("connection ", k, ": graph input ", c.from.port, " does not exist");
                    valid = false;
                }
                break;
            case Endpoint::Node:
                if (c.from.node >= work_.size()) {
                    fail("connection ", k, ": source node ", c.from.node, " does not exist");
                    valid = false;
                } else if (c.from.port >= work_[c.from.node].outputChannels.size()) {
                    fail("connection ", k, ": ", nodeLabel(c.from.node), " has no output port ", c.from.port);
                    valid = false;
                }
                break;
            case Endpoint::GraphOutput:
                fail("connection ", k, ": a graph output cannot be a source");
                valid = false;
                break;
            }
            switch (c.to.endpoint) {
            case Endpoint::GraphOutput:
                if (c.to.port >= patch_.outputs.size()) {
                    fail("connection ", k, ": graph output ", c.to.port, " does not exist");
                    valid = false;
                }
                break;
            case Endpoint::Node:
                if (c.to.node >= work_.size()) {
                    fail("connection ", k, ": destination node ", c.to.node, " does not exist");
                    valid = false;
                } else if (c.to.port >= work_[c.to.node].inputChannels.size()) {
                    fail("connection ", k, ": ", nodeLabel(c.to.node), " has no input port ", c.to.port);
                    valid = false;
                }
                break;
            case Endpoint::GraphInput:
                fail("connection ", k, ": a graph input cannot be a destination");
                valid = false;
                break;
            }
            if (valid && c.feedback && (c.from.endpoint != Endpoint::Node || c.to.endpoint != Endpoint::Node)) {
                fail("connection ", k, ": feedback connections join two nodes");
                valid = false;
            }
            if (!valid) {
                continue;
            }
            if (c.to.endpoint == Endpoint::Node) {
                work_[c.to.node].producers[c.to.port].push_back(k);
            } else {
                outputProducers_[c.to.port].push_back(k);
            }
        }
        return result_.diagnostics.empty();
    }

    /// Channel count of a connection's source, 0 while unresolved.
    [[nodiscard]] std::uint32_t sourceChannels(const Connection& c) const noexcept {
        if (c.from.endpoint == Endpoint::GraphInput) {
            return patch_.inputs[c.from.port].channels;
        }
        return work_[c.from.node].outputChannels[c.from.port];
    }

    bool resolveChannels() {
        for (std::uint32_t i = 0; i < patch_.inputs.size(); ++i) {
            if (patch_.inputs[i].channels == 0) {
                fail("graph input '", patch_.inputs[i].name, "' declares no channels");
            }
        }
        for (std::uint32_t i = 0; i < patch_.outputs.size(); ++i) {
            if (patch_.outputs[i].channels == 0) {
                fail("graph output '", patch_.outputs[i].name, "' declares no channels");
            }
        }
        if (!result_.diagnostics.empty()) {
            return false;
        }
        bool changed = true;
        for (std::size_t pass = 0; changed && pass <= work_.size() + 1; ++pass) {
            changed = false;
            for (std::uint32_t i = 0; i < work_.size(); ++i) {
                NodeWork& w = work_[i];
                const NodeInfo& info = w.instance->info();
                for (std::uint32_t p = 0; p < w.inputChannels.size(); ++p) {
                    if (w.inputChannels[p] != 0) {
                        continue;
                    }
                    std::uint32_t resolved = 0;
                    for (const std::uint32_t k : w.producers[p]) {
                        const std::uint32_t channels = sourceChannels(patch_.connections[k]);
                        if (channels == 0) {
                            continue;
                        }
                        if (resolved != 0 && resolved != channels) {
                            fail(nodeLabel(i), " input '", info.inputs[p].name, "': producers disagree on the channel count (",
                                 resolved, " and ", channels, ")");
                            return false;
                        }
                        resolved = channels;
                    }
                    if (resolved == 0 && w.producers[p].empty()) {
                        resolved = info.inputs[p].channels; // unconnected: the declared shape, ...
                        for (std::uint32_t q = 0; resolved == 0 && q < w.inputChannels.size(); ++q) {
                            resolved = w.inputChannels[q]; // ... else another resolved input, ...
                        }
                        for (std::uint32_t q = 0; resolved == 0 && q < w.outputChannels.size(); ++q) {
                            resolved = w.outputChannels[q]; // ... else a resolved output
                        }
                    }
                    if (resolved != 0) {
                        w.inputChannels[p] = resolved;
                        changed = true;
                    }
                }
                for (std::uint32_t p = 0; p < w.outputChannels.size(); ++p) {
                    if (w.outputChannels[p] != 0) {
                        continue;
                    }
                    std::uint32_t channels = info.outputs[p].channels;
                    if (channels == 0 && !w.inputChannels.empty()) {
                        channels = w.inputChannels[0];
                    }
                    if (channels != 0) {
                        w.outputChannels[p] = channels;
                        changed = true;
                    }
                }
            }
        }
        for (std::uint32_t i = 0; i < work_.size(); ++i) {
            const NodeInfo& info = work_[i].instance->info();
            for (std::uint32_t p = 0; p < work_[i].inputChannels.size(); ++p) {
                if (work_[i].inputChannels[p] == 0) {
                    fail(nodeLabel(i), " input '", info.inputs[p].name, "': channel count could not be resolved (unconnected and undeclared)");
                }
            }
            for (std::uint32_t p = 0; p < work_[i].outputChannels.size(); ++p) {
                if (work_[i].outputChannels[p] == 0) {
                    fail(nodeLabel(i), " output '", info.outputs[p].name, "': channel count could not be resolved");
                }
            }
        }
        for (std::uint32_t o = 0; o < patch_.outputs.size(); ++o) {
            for (const std::uint32_t k : outputProducers_[o]) {
                const std::uint32_t channels = sourceChannels(patch_.connections[k]);
                if (channels != 0 && channels != patch_.outputs[o].channels) {
                    fail("graph output '", patch_.outputs[o].name, "' has ", patch_.outputs[o].channels,
                         " channels but connection ", k, " carries ", channels);
                }
            }
        }
        return result_.diagnostics.empty();
    }

    /// Non-feedback node-to-node edges: producers of each node.
    [[nodiscard]] std::vector<std::uint32_t> producerNodes(std::uint32_t node) const {
        std::vector<std::uint32_t> out;
        for (const auto& port : work_[node].producers) {
            for (const std::uint32_t k : port) {
                const Connection& c = patch_.connections[k];
                if (!c.feedback && c.from.endpoint == Endpoint::Node) {
                    out.push_back(c.from.node);
                }
            }
        }
        return out;
    }

    bool checkCycles() {
        // Depth-first search with colours over non-feedback edges.
        std::vector<std::uint8_t> colour(work_.size(), 0);
        std::vector<std::uint32_t> stack;
        std::vector<std::vector<std::uint32_t>> consumers(work_.size());
        for (std::uint32_t i = 0; i < work_.size(); ++i) {
            for (const std::uint32_t p : producerNodes(i)) {
                consumers[p].push_back(i);
            }
        }
        for (std::uint32_t root = 0; root < work_.size(); ++root) {
            if (colour[root] != 0) {
                continue;
            }
            // iterative DFS: (node, next child index)
            std::vector<std::pair<std::uint32_t, std::size_t>> frames;
            frames.emplace_back(root, 0);
            colour[root] = 1;
            while (!frames.empty()) {
                auto& [node, next] = frames.back();
                if (next < consumers[node].size()) {
                    const std::uint32_t child = consumers[node][next++];
                    if (colour[child] == 1) {
                        fail("cycle through ", nodeLabel(child), " without a feedback connection");
                        return false;
                    }
                    if (colour[child] == 0) {
                        colour[child] = 1;
                        frames.emplace_back(child, 0);
                    }
                } else {
                    colour[node] = 2;
                    frames.pop_back();
                }
            }
        }
        return true;
    }

    /// Depth-first schedule: a node is emitted once every producer has been, and its consumers are
    /// tried immediately afterwards so chains stay adjacent.
    bool schedule() {
        const std::size_t n = work_.size();
        std::vector<std::uint32_t> remaining(n, 0);
        std::vector<std::vector<std::uint32_t>> consumers(n);
        for (std::uint32_t i = 0; i < n; ++i) {
            const std::vector<std::uint32_t> producers = producerNodes(i);
            remaining[i] = static_cast<std::uint32_t>(producers.size());
            for (const std::uint32_t p : producers) {
                consumers[p].push_back(i);
            }
        }
        std::vector<std::uint32_t> ready;
        for (std::uint32_t i = static_cast<std::uint32_t>(n); i-- > 0;) {
            if (remaining[i] == 0) {
                ready.push_back(i); // reversed so that lower indices pop first
            }
        }
        while (!ready.empty()) {
            const std::uint32_t node = ready.back();
            ready.pop_back();
            order_.push_back(node);
            work_[node].scheduled = true;
            for (std::uint32_t k = static_cast<std::uint32_t>(consumers[node].size()); k-- > 0;) {
                const std::uint32_t consumer = consumers[node][k];
                if (--remaining[consumer] == 0) {
                    ready.push_back(consumer);
                }
            }
        }
        if (order_.size() != n) {
            fail("internal: schedule left ", n - order_.size(), " nodes unscheduled");
            return false;
        }
        return true;
    }

    /// Splits the nodes into tasks (docs/MULTICORE.md §3): a node whose only non-feedback
    /// producer has it as its only consumer joins the producer's task, every other node starts
    /// one; the epilogue (graph outputs, ring advance) follows every task.
    bool partition() {
        const std::size_t n = work_.size();
        std::vector<std::vector<std::uint32_t>> consumers(n);
        for (const Connection& c : patch_.connections) {
            if (!c.feedback && c.from.endpoint == Endpoint::Node && c.to.endpoint == Endpoint::Node) {
                std::vector<std::uint32_t>& list = consumers[c.from.node];
                if (std::find(list.begin(), list.end(), c.to.node) == list.end()) {
                    list.push_back(c.to.node);
                }
            }
        }
        taskOf_.assign(n, kNone);
        taskCount_ = 0;
        for (const std::uint32_t node : order_) {
            std::vector<std::uint32_t> producers = producerNodes(node);
            std::sort(producers.begin(), producers.end());
            producers.erase(std::unique(producers.begin(), producers.end()), producers.end());
            if (producers.size() == 1 && consumers[producers[0]].size() == 1 && taskOf_[producers[0]] != kNone) {
                taskOf_[node] = taskOf_[producers[0]];
            } else {
                taskOf_[node] = taskCount_++;
            }
        }
        epilogue_ = taskCount_++;
        std::vector<rt::TaskEdge> edges;
        for (const Connection& c : patch_.connections) {
            if (!c.feedback && c.from.endpoint == Endpoint::Node && c.to.endpoint == Endpoint::Node && taskOf_[c.from.node] != taskOf_[c.to.node]) {
                edges.push_back(rt::TaskEdge{taskOf_[c.from.node], taskOf_[c.to.node]});
            }
        }
        for (std::uint32_t t = 0; t < epilogue_; ++t) {
            edges.push_back(rt::TaskEdge{t, epilogue_});
        }
        const base::Status configured = plan_->tasks_.configure(*setup_.nrt, taskCount_, edges);
        if (!configured.ok()) {
            fail("internal: task partition: ", configured.error().message);
            return false;
        }
        taskLevel_.assign(taskCount_, 0);
        for (std::uint32_t t = 0; t < taskCount_; ++t) {
            taskLevel_[t] = plan_->tasks_.levelOf(t);
        }
        taskSteps_.assign(taskCount_, {});
        taskInputs_.assign(taskCount_, 1);
        taskOutputs_.assign(taskCount_, 1);
        taskCrossfades_.assign(taskCount_, false);
        plan_->nodeTask_ = taskOf_;
        bool parallelisable = false;
        for (std::uint32_t level = 0; level < plan_->tasks_.levelCount(); ++level) {
            parallelisable = parallelisable || plan_->tasks_.levelSize(level) > 1;
        }
        plan_->parallelisable_ = parallelisable;
        return true;
    }

    void enterTask(std::uint32_t task) {
        currentTask_ = task;
        currentLevel_ = taskLevel_[task];
    }

    void emitStep(Step step) {
        if (step.kind == StepKind::Crossfade) {
            taskCrossfades_[currentTask_] = true;
        }
        taskSteps_[currentTask_].push_back(builder_.step(step));
    }

    [[nodiscard]] Frames connectionLatency(const Connection& c) const noexcept {
        if (c.feedback || c.from.endpoint == Endpoint::GraphInput) {
            return 0;
        }
        return work_[c.from.node].outLatency;
    }

    void propagateLatency() {
        for (const std::uint32_t node : order_) {
            NodeWork& w = work_[node];
            Frames inLatency = 0;
            for (const auto& port : w.producers) {
                for (const std::uint32_t k : port) {
                    inLatency = std::max(inLatency, connectionLatency(patch_.connections[k]));
                }
            }
            w.inLatency = inLatency;
            const Frames own = patch_.nodes[node].bypassed ? Frames{0} : w.instance->latency();
            w.outLatency = inLatency + own;
        }
        Frames outputLatency = 0;
        for (std::uint32_t o = 0; o < patch_.outputs.size(); ++o) {
            for (const std::uint32_t k : outputProducers_[o]) {
                outputLatency = std::max(outputLatency, connectionLatency(patch_.connections[k]));
            }
        }
        plan_->latency_ = patch_.alignLatency ? outputLatency : outputLatency;
    }

    bool prepareNodes() {
        for (std::uint32_t i = 0; i < work_.size(); ++i) {
            NodeSetup nodeSetup;
            nodeSetup.sampleRate = setup_.sampleRate;
            nodeSetup.maxFrames = setup_.maxFrames;
            nodeSetup.inputChannels = work_[i].inputChannels;
            nodeSetup.outputChannels = work_[i].outputChannels;
            nodeSetup.nrt = setup_.nrt;
            const base::Status status = work_[i].instance->prepare(nodeSetup);
            if (!status.ok()) {
                fail(nodeLabel(i), ": prepare failed: ", status.error().message);
                if (patch_.nodes[i].kind == GroupNode::kKind) {
                    for (const std::string& line : static_cast<GroupNode*>(work_[i].instance.get())->diagnostics()) {
                        fail("  in ", nodeLabel(i), ": ", line);
                    }
                }
            }
        }
        // Latency may depend on preparation (delay lines sized at prepare): recompute.
        if (result_.diagnostics.empty()) {
            propagateLatency();
        }
        return result_.diagnostics.empty();
    }

    // ---- slots -----------------------------------------------------------------------------------

    std::uint32_t allocateSlot(std::uint32_t channels) {
        std::uint32_t buffer = kNone;
        for (std::size_t i = 0; i < freeBuffers_.size(); ++i) {
            const FreeBuffer& f = freeBuffers_[i];
            // Reuse across tasks only from an earlier level: tasks of one level may run at once.
            if (bufferChannels_[f.buffer] == channels && (f.task == currentTask_ || f.level < currentLevel_)) {
                buffer = f.buffer;
                freeBuffers_.erase(freeBuffers_.begin() + static_cast<std::ptrdiff_t>(i));
                break;
            }
        }
        if (buffer == kNone) {
            buffer = builder_.addBuffer(*setup_.nrt, channels);
            bufferChannels_.push_back(channels);
        }
        const std::uint32_t slot = builder_.addSlot(buffer, channels, false);
        slots_.push_back(SlotState{buffer, channels, 0, false, {}});
        touch(slot); // the task that writes it
        return slot;
    }

    void retain(std::uint32_t slot) { ++slots_[slot].refs; }

    /// Notes that the current task writes or reads `slot`.
    void touch(std::uint32_t slot) {
        SlotState& s = slots_[slot];
        if (s.external) {
            return;
        }
        for (const std::pair<std::uint32_t, std::uint32_t>& t : s.touched) {
            if (t.first == currentTask_) {
                return;
            }
        }
        s.touched.emplace_back(currentTask_, currentLevel_);
    }

    /// True when every task that has touched `slot` is the current task or of an earlier level, so
    /// that none of them can be reading it while the current task writes it. Tasks of one level run
    /// at once, and a task of a later level runs after.
    [[nodiscard]] bool othersAreDoneWith(std::uint32_t slot) const noexcept {
        for (const std::pair<std::uint32_t, std::uint32_t>& t : slots_[slot].touched) {
            if (t.first != currentTask_ && t.second >= currentLevel_) {
                return false;
            }
        }
        return true;
    }

    /// Gives a slot's buffer back, tagged with who touched it. Until 2026-11-12 the tag was the task
    /// and the level of whichever consumer was emitted last, so a buffer could be handed to a task
    /// that ran before, or beside, a consumer emitted earlier (found by reading, in the review's
    /// second pass).
    void giveBack(const SlotState& s) {
        std::uint32_t task = kNone;
        std::uint32_t level = currentLevel_;
        bool one = true;
        for (std::size_t i = 0; i < s.touched.size(); ++i) {
            level = i == 0 ? s.touched[i].second : std::max(level, s.touched[i].second);
            if (i == 0) {
                task = s.touched[i].first;
            } else if (s.touched[i].first != task) {
                one = false;
            }
        }
        freeBuffers_.push_back(FreeBuffer{s.buffer, one ? task : kNone, level});
    }

    void release(std::uint32_t slot) {
        SlotState& s = slots_[slot];
        if (s.external) {
            return;
        }
        KEEL_ASSERT(s.refs > 0);
        touch(slot); // the task that read it
        if (--s.refs == 0) {
            giveBack(s);
        }
    }

    [[nodiscard]] std::uint32_t sourceSlot(const Connection& c) const noexcept {
        if (c.from.endpoint == Endpoint::GraphInput) {
            return inputSlots_[c.from.port];
        }
        return work_[c.from.node].outputSlots[c.from.port];
    }

    std::uint32_t addLine(std::uint32_t channels, Frames delay, const Plan::RingKey& key) {
        Plan::Line line;
        line.channels = channels;
        line.delay = delay;
        line.capacity = nextPowerOfTwo(static_cast<std::uint64_t>(delay) + setup_.maxFrames + 1);
        line.data.assign(static_cast<std::size_t>(channels) * line.capacity, 0.0f);
        line.key = key;
        plan_->lines_.push_back(std::move(line));
        return static_cast<std::uint32_t>(plan_->lines_.size() - 1);
    }

    [[nodiscard]] Plan::RingKey keyOf(const Connection& c, std::uint32_t channels, Frames delay) const noexcept {
        Plan::RingKey key;
        key.from = c.from.endpoint == Endpoint::Node ? patch_.nodes[c.from.node].identity : 0;
        key.fromPort = c.from.port;
        key.to = c.to.endpoint == Endpoint::Node ? patch_.nodes[c.to.node].identity : 0;
        key.toPort = c.to.port;
        key.channels = channels;
        key.delay = delay;
        return key;
    }

    /// Adds one producer's signal into `dst` (already holding a value), delayed by `delay` frames
    /// when alignment asks for it.
    void mixInto(std::uint32_t dst, std::uint32_t srcSlot, Frames delay, const Connection& c, std::uint32_t channels, bool first) {
        if (delay > 0) {
            if (first) {
                emitStep(Step{StepKind::Copy, 0, srcSlot, dst});
                emitStep(Step{StepKind::Delay, 0, 0, dst, addLine(channels, delay, keyOf(c, channels, delay))});
            } else {
                const std::uint32_t temp = allocateSlot(channels);
                retain(temp);
                emitStep(Step{StepKind::Copy, 0, srcSlot, temp});
                emitStep(Step{StepKind::Delay, 0, 0, temp, addLine(channels, delay, keyOf(c, channels, delay))});
                emitStep(Step{StepKind::Add, 0, temp, dst});
                release(temp);
            }
        } else if (first) {
            emitStep(Step{StepKind::Copy, 0, srcSlot, dst});
        } else {
            emitStep(Step{StepKind::Add, 0, srcSlot, dst});
        }
    }

    /// Builds the slot feeding `node`'s input `port`. Returns the slot (retained once for the node).
    std::uint32_t buildInput(std::uint32_t node, std::uint32_t port) {
        NodeWork& w = work_[node];
        const std::uint32_t channels = w.inputChannels[port];
        const std::vector<std::uint32_t>& producers = w.producers[port];
        const Frames target = patch_.alignLatency ? w.inLatency : Frames{0};

        // A single, undelayed, non-feedback producer: share its slot.
        if (producers.size() == 1) {
            const Connection& c = patch_.connections[producers[0]];
            const Frames delay = patch_.alignLatency ? target - connectionLatency(c) : Frames{0};
            if (!c.feedback && delay == 0) {
                return sourceSlot(c); // the producer counted this consumer's reference
            }
        }
        const std::uint32_t slot = allocateSlot(channels);
        retain(slot);
        if (producers.empty()) {
            emitStep(Step{StepKind::Clear, 0, 0, slot});
            return slot;
        }
        bool first = true;
        for (const std::uint32_t k : producers) {
            const Connection& c = patch_.connections[k];
            if (c.feedback) {
                const std::uint32_t ring = ringIndex_[k];
                if (first) {
                    emitStep(Step{StepKind::FeedbackRead, 0, 0, slot, ring});
                } else {
                    const std::uint32_t temp = allocateSlot(channels);
                    retain(temp);
                    emitStep(Step{StepKind::FeedbackRead, 0, 0, temp, ring});
                    emitStep(Step{StepKind::Add, 0, temp, slot});
                    release(temp);
                }
            } else {
                const Frames delay = patch_.alignLatency ? target - connectionLatency(c) : Frames{0};
                mixInto(slot, sourceSlot(c), delay, c, channels, first);
            }
            first = false;
        }
        return slot;
    }

    bool emit() {
        // External slots for the graph's ports.
        inputSlots_.clear();
        for (std::uint32_t i = 0; i < patch_.inputs.size(); ++i) {
            const std::uint32_t slot = builder_.addSlot(Plan::kExternalFlag | i, patch_.inputs[i].channels, false);
            slots_.push_back(SlotState{Plan::kExternalFlag | i, patch_.inputs[i].channels, 1, true, {}});
            inputSlots_.push_back(slot);
            plan_->inputChannels_.push_back(patch_.inputs[i].channels);
        }
        outputSlots_.clear();
        for (std::uint32_t o = 0; o < patch_.outputs.size(); ++o) {
            const std::uint32_t slot = builder_.addSlot(Plan::kExternalFlag | o, patch_.outputs[o].channels, true);
            slots_.push_back(SlotState{Plan::kExternalFlag | o, patch_.outputs[o].channels, 1, true, {}});
            outputSlots_.push_back(slot);
            plan_->outputChannels_.push_back(patch_.outputs[o].channels);
        }
        // Feedback rings, one per feedback connection.
        ringIndex_.assign(patch_.connections.size(), kNone);
        for (std::uint32_t k = 0; k < patch_.connections.size(); ++k) {
            const Connection& c = patch_.connections[k];
            if (!c.feedback) {
                continue;
            }
            const std::uint32_t channels = work_[c.to.node].inputChannels[c.to.port];
            const Frames delay = std::max(c.feedbackDelay, setup_.maxFrames);
            Plan::Ring ring;
            ring.channels = channels;
            ring.delay = delay;
            ring.capacity = nextPowerOfTwo(static_cast<std::uint64_t>(delay) + setup_.maxFrames + 1);
            ring.data.assign(static_cast<std::size_t>(channels) * ring.capacity, 0.0f);
            ring.key = keyOf(c, channels, delay);
            plan_->rings_.push_back(std::move(ring));
            ringIndex_[k] = static_cast<std::uint32_t>(plan_->rings_.size() - 1);
        }
        // Per-node steps in schedule order, each inside its task.
        for (const std::uint32_t node : order_) {
            enterTask(taskOf_[node]);
            NodeWork& w = work_[node];
            const NodeInfo& info = w.instance->info();
            const bool bypassed = patch_.nodes[node].bypassed;
            std::vector<std::uint32_t> inputSlots;
            for (std::uint32_t p = 0; p < w.inputChannels.size(); ++p) {
                inputSlots.push_back(buildInput(node, p));
            }
            const bool runtimeBypass = !bypassed && patch_.nodes[node].bypassParam != PatchNode::kNoParam;
            w.outputSlots.assign(w.outputChannels.size(), kNone);
            for (std::uint32_t p = 0; p < w.outputChannels.size(); ++p) {
                const std::uint32_t channels = w.outputChannels[p];
                // A runtime-bypassable node never runs in place: the dry input feeds the crossfade.
                // In place needs more than the last reference: every other consumer must have run
                // before this task does in a parallel block as well. The reference count is along
                // the emission order, where "the others have let go" is true of a sibling that
                // runs at the same time on another worker (a plain fan-out of two gains: one read
                // the source while the other scaled it in place), and of a consumer emitted earlier
                // on a later level, which then read this node's output for its input - on every
                // parallel block, with no race needed. Found by reading, 2026-11-12.
                const bool canShare = !bypassed && !runtimeBypass && info.inPlace && p < inputSlots.size() &&
                                      !slots_[inputSlots[p]].external && slots_[inputSlots[p]].refs == 1 &&
                                      slots_[inputSlots[p]].channels == channels && othersAreDoneWith(inputSlots[p]);
                if (canShare) {
                    w.outputSlots[p] = inputSlots[p]; // the input dies here: process in place
                    touch(inputSlots[p]);
                    retain(inputSlots[p]);
                } else {
                    w.outputSlots[p] = allocateSlot(channels);
                    retain(w.outputSlots[p]);
                }
            }
            if (bypassed) {
                for (std::uint32_t p = 0; p < w.outputSlots.size(); ++p) {
                    if (p < inputSlots.size() && w.inputChannels[p] == w.outputChannels[p]) {
                        emitStep(Step{StepKind::Copy, 0, inputSlots[p], w.outputSlots[p]});
                    } else {
                        emitStep(Step{StepKind::Clear, 0, 0, w.outputSlots[p]});
                    }
                }
            } else {
                Step step;
                step.kind = StepKind::Process;
                step.node = node;
                step.slotsBegin = static_cast<std::uint32_t>(plan_->stepSlots_.size());
                step.inputs = static_cast<std::uint32_t>(inputSlots.size());
                step.outputs = static_cast<std::uint32_t>(w.outputSlots.size());
                for (const std::uint32_t s : inputSlots) {
                    plan_->stepSlots_.push_back(s);
                }
                for (const std::uint32_t s : w.outputSlots) {
                    plan_->stepSlots_.push_back(s);
                }
                emitStep(step);
                taskInputs_[currentTask_] = std::max(taskInputs_[currentTask_], step.inputs);
                taskOutputs_[currentTask_] = std::max(taskOutputs_[currentTask_], step.outputs);
                if (runtimeBypass) {
                    // Crossfade each output with its dry input, delayed by the node's latency so
                    // that toggling never moves the signal in time.
                    const Frames nodeLatency = w.instance->latency();
                    for (std::uint32_t p = 0; p < w.outputSlots.size() && p < inputSlots.size(); ++p) {
                        if (w.inputChannels[p] != w.outputChannels[p]) {
                            continue;
                        }
                        std::uint32_t dry = inputSlots[p];
                        std::uint32_t temp = kNone;
                        if (nodeLatency > 0) {
                            temp = allocateSlot(w.outputChannels[p]);
                            retain(temp);
                            emitStep(Step{StepKind::Copy, 0, dry, temp});
                            Plan::RingKey key;
                            key.from = patch_.nodes[node].identity;
                            key.fromPort = p;
                            key.to = patch_.nodes[node].identity;
                            key.toPort = 0x80000000u | p; // distinct from compensation lines
                            key.channels = w.outputChannels[p];
                            key.delay = nodeLatency;
                            emitStep(Step{StepKind::Delay, 0, 0, temp, addLine(w.outputChannels[p], nodeLatency, key)});
                            dry = temp;
                        }
                        Step fade;
                        fade.kind = StepKind::Crossfade;
                        fade.src = dry;
                        fade.dst = w.outputSlots[p];
                        fade.param = patch_.nodes[node].bypassParam;
                        emitStep(fade);
                        if (temp != kNone) {
                            release(temp);
                        }
                    }
                }
            }
            // The node (and its crossfades) consumed its inputs.
            for (const std::uint32_t s : inputSlots) {
                release(s);
            }
            // Feedback writes from this node's outputs, then the outputs' consumer references.
            for (std::uint32_t k = 0; k < patch_.connections.size(); ++k) {
                const Connection& c = patch_.connections[k];
                if (c.feedback && c.from.endpoint == Endpoint::Node && c.from.node == node) {
                    emitStep(Step{StepKind::FeedbackWrite, 0, w.outputSlots[c.from.port], 0, ringIndex_[k]});
                }
            }
            // Outputs stay alive until every non-feedback consumer has run: count consumers.
            for (std::uint32_t p = 0; p < w.outputSlots.size(); ++p) {
                std::int32_t consumers = 0;
                for (const Connection& c : patch_.connections) {
                    if (!c.feedback && c.from.endpoint == Endpoint::Node && c.from.node == node && c.from.port == p) {
                        ++consumers;
                    }
                }
                // One reference was taken at allocation for the node itself; hand it to the consumers.
                slots_[w.outputSlots[p]].refs += consumers - 1;
                if (slots_[w.outputSlots[p]].refs == 0) {
                    giveBack(slots_[w.outputSlots[p]]);
                }
            }
        }
        // Graph outputs: copy or sum the producers into the external buffers (the epilogue task).
        enterTask(epilogue_);
        for (std::uint32_t o = 0; o < patch_.outputs.size(); ++o) {
            const std::uint32_t channels = patch_.outputs[o].channels;
            const std::vector<std::uint32_t>& producers = outputProducers_[o];
            if (producers.empty()) {
                emitStep(Step{StepKind::Clear, 0, 0, outputSlots_[o]});
                continue;
            }
            bool first = true;
            for (const std::uint32_t k : producers) {
                const Connection& c = patch_.connections[k];
                const Frames delay = patch_.alignLatency ? plan_->latency_ - connectionLatency(c) : Frames{0};
                mixInto(outputSlots_[o], sourceSlot(c), delay, c, channels, first);
                first = false;
            }
        }
        emitStep(Step{StepKind::AdvanceRings});
        // Staged ports for jobs on workers (plan-owned copies of the host's buffers).
        for (const std::uint32_t channels : plan_->inputChannels_) {
            plan_->stagedInputs_.emplace_back(*setup_.nrt, channels, setup_.maxFrames);
            plan_->stagedInputViews_.emplace_back();
        }
        for (const std::uint32_t channels : plan_->outputChannels_) {
            plan_->stagedOutputs_.emplace_back(*setup_.nrt, channels, setup_.maxFrames);
            plan_->stagedOutputViews_.emplace_back();
            plan_->hostOutputViews_.emplace_back();
        }
        // The plan's task tables and per-task scratch.
        plan_->taskCount_ = taskCount_;
        plan_->taskBegin_.clear();
        plan_->taskSteps_.clear();
        plan_->scratch_.clear();
        plan_->scratch_.resize(taskCount_);
        for (std::uint32_t t = 0; t < taskCount_; ++t) {
            plan_->taskBegin_.push_back(static_cast<std::uint32_t>(plan_->taskSteps_.size()));
            for (const std::uint32_t step : taskSteps_[t]) {
                plan_->taskSteps_.push_back(step);
            }
            plan_->scratch_[t].inputViews.assign(taskInputs_[t], audio::View<const float>{});
            plan_->scratch_[t].outputViews.assign(taskOutputs_[t], audio::View<float>{});
            plan_->scratch_[t].laneScratch.assign(taskCrossfades_[t] ? setup_.maxFrames : 0, 0.0f);
        }
        plan_->taskBegin_.push_back(static_cast<std::uint32_t>(plan_->taskSteps_.size()));
        return true;
    }

    void finish() {
        plan_->nodes_.reserve(work_.size());
        for (std::uint32_t i = 0; i < work_.size(); ++i) {
            plan_->nodes_.push_back(std::move(work_[i].instance));
            plan_->identities_.push_back(patch_.nodes[i].identity);
            plan_->names_.push_back(patch_.nodes[i].name);
            if (patch_.nodes[i].identity != 0) {
                plan_->identityOrder_.push_back(i);
            }
        }
        std::sort(plan_->identityOrder_.begin(), plan_->identityOrder_.end(),
                  [&](std::uint32_t a, std::uint32_t b) { return plan_->identities_[a] < plan_->identities_[b]; });
    }

    const Patch& patch_;
    const NodeRegistry& registry_;
    const Setup& setup_;
    CompileResult& result_;
    const std::vector<LoweredGroup>& groups_;
    std::unique_ptr<Plan> plan_;
    PlanBuilder builder_;
    std::vector<NodeWork> work_;
    std::vector<std::vector<std::uint32_t>> outputProducers_;
    std::vector<std::uint32_t> order_;
    std::vector<SlotState> slots_;
    std::vector<std::uint32_t> bufferChannels_;
    std::vector<FreeBuffer> freeBuffers_;
    // Tasks.
    std::vector<std::uint32_t> taskOf_;
    std::vector<std::uint32_t> taskLevel_;
    std::vector<std::vector<std::uint32_t>> taskSteps_;
    std::vector<std::uint32_t> taskInputs_;
    std::vector<std::uint32_t> taskOutputs_;
    std::vector<bool> taskCrossfades_;
    std::uint32_t taskCount_ = 0;
    std::uint32_t epilogue_ = 0;
    std::uint32_t currentTask_ = 0;
    std::uint32_t currentLevel_ = 0;
    std::vector<std::uint32_t> inputSlots_;
    std::vector<std::uint32_t> outputSlots_;
    std::vector<std::uint32_t> ringIndex_;
};

} // namespace detail

CompileResult compile(const Patch& patch, const NodeRegistry& registry, const Setup& setup) {
    CompileResult result;
    if (patch.groups.empty()) {
        const std::vector<LoweredGroup> none;
        detail::CompilerBuild build(patch, registry, setup, result, none);
        build.run();
        return result;
    }
    LoweredPatch lowered = lowerGroups(patch);
    if (!lowered.ok()) {
        result.diagnostics = std::move(lowered.diagnostics);
        return result;
    }
    detail::CompilerBuild build(lowered.outer, registry, setup, result, lowered.groups);
    build.run();
    return result;
}

} // namespace keel::graph
