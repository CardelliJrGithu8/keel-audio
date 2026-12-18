#pragma once

#include <keel/audio/buffer.hpp>
#include <keel/audio/view.hpp>
#include <keel/base/types.hpp>
#include <keel/graph/node.hpp>
#include <keel/graph/patch.hpp>
#include <keel/rt/task_set.hpp>

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

// The immutable, executable form of a Patch (docs/ARCHITECTURE.md §8, ADR-0008): node instances
// prepared at compile time, buffer slots assigned by liveness, a flat list of steps in schedule
// order, feedback rings and compensation delays aligned to the absolute sample position. A Plan
// is built by graph::compile() and never modified afterwards except through the two realtime
// entry points: execute() and adoptStateFrom() (at adoption, on the audio thread, RS-16).
//
// Buffer slots: a slot is a logical signal (one connection endpoint's data) bound to a physical
// buffer; slots whose last consumer has run give their buffer back for reuse. Graph inputs and
// outputs are external slots bound to the host's views at execute time.
//
// Tasks (M10, docs/MULTICORE.md §3): the steps are partitioned into tasks, one per chain of
// single-producer single-consumer nodes plus an epilogue (the graph outputs and the feedback
// ring advance) that follows every other task, and the tasks form an rt::TaskSet whose levels
// respect the dependencies. Each task owns its scratch, buffers freed by a task are reused only
// by the same task or by tasks of a later level, and the serial order of the tasks is the
// emission order, so execute() and a parallel run through Runtime produce the same samples.

namespace keel::graph {

namespace detail {
class CompilerBuild;
}

enum class StepKind : std::uint8_t {
    Clear,         ///< dst = 0
    Copy,          ///< dst = src
    Add,           ///< dst += src
    Process,       ///< node(inputs) -> outputs
    FeedbackRead,  ///< dst = ring delayed by its declared delay
    FeedbackWrite, ///< ring <- src
    Delay,         ///< dst delayed in place by a compensation line
    Crossfade,     ///< dst (wet, in place) = src (dry) * b + dst * (1 - b), b from the lane of `param`
    AdvanceRings,  ///< every feedback ring's head moves by the block (the epilogue's last step)
};

struct Step {
    StepKind kind = StepKind::Clear;
    std::uint32_t node = 0;       ///< Process: node index
    std::uint32_t src = 0;        ///< Copy/Add/FeedbackWrite: source slot
    std::uint32_t dst = 0;        ///< Clear/Copy/Add/FeedbackRead/Delay: destination slot
    std::uint32_t line = 0;       ///< FeedbackRead/FeedbackWrite: ring index; Delay: line index
    std::uint32_t slotsBegin = 0; ///< Process: first entry in the plan's slot list
    std::uint32_t inputs = 0;     ///< Process: input slot count (inputs precede outputs)
    std::uint32_t outputs = 0;    ///< Process: output slot count
    std::uint32_t param = 0;      ///< Crossfade: parameter index of the bypass lane
};

/// Realtime-side context of one execution.
struct ExecContext {
    std::span<const audio::View<const float>> inputs{};  ///< one per graph input port
    std::span<const audio::View<float>> outputs{};       ///< one per graph output port
    Frames frames = 0;
    base::SamplePosition position = 0;
    const params::Pipeline* params = nullptr; ///< the product's pipeline (outer plans)
    const LaneSource* lanes = nullptr;         ///< overrides `params` when set (inner plans)
    rt::Realtime* rt = nullptr;
    rt::WorkerSource* workers = nullptr;       ///< workers for the block (Runtime::process); null: serial
    std::uint64_t budgetNanos = 0;             ///< the block's time budget (0: the executor's default)
};

class Plan {
public:
    static constexpr std::uint32_t kExternalFlag = 0x80000000u;

    Plan() = default;
    Plan(const Plan&) = delete;
    Plan& operator=(const Plan&) = delete;

    // ---- Control ---------------------------------------------------------------------------------
    [[nodiscard]] Frames latency() const noexcept { return latency_; }
    [[nodiscard]] Frames maxFrames() const noexcept { return maxFrames_; }
    [[nodiscard]] double sampleRate() const noexcept { return sampleRate_; }
    [[nodiscard]] std::uint32_t nodeCount() const noexcept { return static_cast<std::uint32_t>(nodes_.size()); }
    [[nodiscard]] std::uint32_t stepCount() const noexcept { return static_cast<std::uint32_t>(steps_.size()); }
    [[nodiscard]] std::uint32_t bufferCount() const noexcept { return static_cast<std::uint32_t>(buffers_.size()); }
    [[nodiscard]] std::uint32_t slotCount() const noexcept { return static_cast<std::uint32_t>(slotBuffer_.size()); }
    [[nodiscard]] std::uint32_t inputCount() const noexcept { return inputChannels_.size() > 0 ? static_cast<std::uint32_t>(inputChannels_.size()) : 0; }
    [[nodiscard]] std::uint32_t outputCount() const noexcept { return static_cast<std::uint32_t>(outputChannels_.size()); }
    [[nodiscard]] std::span<const std::uint32_t> inputChannels() const noexcept { return inputChannels_; }
    [[nodiscard]] std::span<const std::uint32_t> outputChannels() const noexcept { return outputChannels_; }
    [[nodiscard]] std::span<const Step> steps() const noexcept { return steps_; }
    [[nodiscard]] Node* node(std::uint32_t index) noexcept { return index < nodes_.size() ? nodes_[index].get() : nullptr; }
    [[nodiscard]] const Node* node(std::uint32_t index) const noexcept { return index < nodes_.size() ? nodes_[index].get() : nullptr; }
    [[nodiscard]] Node* findNode(NodeIdentity identity) noexcept;
    [[nodiscard]] const Node* findNode(NodeIdentity identity) const noexcept;
    [[nodiscard]] std::uint32_t indexOf(NodeIdentity identity) const noexcept KEEL_RT; ///< kNone when absent
    [[nodiscard]] const std::string& nodeName(std::uint32_t index) const noexcept { return names_[index]; }
    [[nodiscard]] std::string describe() const;

    static constexpr std::uint32_t kNone = 0xFFFFFFFFu;

    // ---- Realtime --------------------------------------------------------------------------------
    /// Runs every step for `context.frames` frames. Precondition: the context carries the plan's
    /// input and output port counts and frames <= maxFrames().
    void execute(ExecContext& context) noexcept;

    /// Clears every node, ring and delay line; keeps allocations.
    void reset() noexcept;

    /// Takes the signal state of `previous` for every node with the same identity and layout, and
    /// for every feedback ring and compensation line with the same key. O(1) per item after a
    /// binary search. Returns the number of nodes that adopted.
    std::uint32_t adoptStateFrom(Plan& previous) noexcept KEEL_RT;

    // ---- Tasks -----------------------------------------------------------------------------------
    [[nodiscard]] std::uint32_t taskCount() const noexcept { return taskCount_; }
    [[nodiscard]] rt::TaskSet& taskSet() noexcept { return tasks_; }
    [[nodiscard]] const rt::TaskSet& taskSet() const noexcept { return tasks_; }
    /// True when some level holds more than one task, so workers could help.
    [[nodiscard]] bool parallelisable() const noexcept { return parallelisable_; }
    /// Whether a retired plan may be deleted: false while its task set is referenced (a
    /// participant inside a job, or a dispatched worker that has not left the set; the
    /// rt::Handoff asks before reclaiming). Control.
    [[nodiscard]] bool releasable() const noexcept { return !tasks_.referenced(); }
    /// The task a node's Process step belongs to.
    [[nodiscard]] std::uint32_t taskOfNode(std::uint32_t node) const noexcept { return node < nodeTask_.size() ? nodeTask_[node] : kNone; }
    /// Runs one task's steps with the task's own scratch: any thread, one participant per task
    /// at a time, after the tasks it depends on. `rt` is the running thread's token (may be null
    /// in tests). Stops between steps once the task set was abandoned.
    void executeTask(std::uint32_t task, ExecContext& context, const LaneSource& lanes, rt::Realtime* rt) noexcept;

    /// A job for the block's workers over plan-owned memory: the graph inputs are staged into
    /// the plan's buffers and the outputs rendered into the plan's, so a task never touches the
    /// host's buffers or the caller's stack, whichever thread finishes it and whenever
    /// (docs/MULTICORE.md §2). beginJob() before the executor runs, executeJobTask() from the
    /// task function, finishJob() after a completed run copies the outputs to the host's views.
    void beginJob(const ExecContext& context) noexcept;
    void executeJobTask(std::uint32_t task, rt::Realtime* rt) noexcept;
    void finishJob() noexcept;

private:
    friend struct PlanBuilder;
    friend class detail::CompilerBuild;

    struct RingKey {
        NodeIdentity from = 0;
        std::uint32_t fromPort = 0;
        NodeIdentity to = 0;
        std::uint32_t toPort = 0;
        std::uint32_t channels = 0;
        Frames delay = 0;
        [[nodiscard]] bool operator==(const RingKey&) const noexcept = default;
    };

    struct Ring { // feedback: written after the producer, read before the consumer, D >= maxFrames
        std::vector<float> data;
        std::uint32_t channels = 0;
        std::uint32_t capacity = 0; ///< power of two
        std::uint64_t head = 0;
        Frames delay = 0;
        RingKey key{};
    };

    struct Line { // compensation delay applied in place to one slot
        std::vector<float> data;
        std::uint32_t channels = 0;
        std::uint32_t capacity = 0;
        std::uint64_t head = 0;
        Frames delay = 0;
        RingKey key{};
    };

    struct Scratch {
        std::vector<audio::View<const float>> inputViews;
        std::vector<audio::View<float>> outputViews;
        std::vector<float> laneScratch; ///< maxFrames when the task has a Crossfade step
    };

    [[nodiscard]] audio::View<const float> readView(std::uint32_t slot, const ExecContext& context) const noexcept;
    [[nodiscard]] audio::View<float> writeView(std::uint32_t slot, const ExecContext& context) noexcept;
    void executeStep(const Step& step, ExecContext& context, const LaneSource& lanes, Scratch& scratch, rt::Realtime* rt) noexcept;

    double sampleRate_ = 48000.0;
    Frames maxFrames_ = 0;
    Frames latency_ = 0;
    std::vector<std::unique_ptr<Node>> nodes_;
    std::vector<NodeIdentity> identities_;
    std::vector<std::string> names_;
    std::vector<std::uint32_t> identityOrder_; ///< node indices sorted by identity (non-zero only)
    std::vector<std::uint32_t> inputChannels_;
    std::vector<std::uint32_t> outputChannels_;
    std::vector<audio::Buffer<float>> buffers_;
    std::vector<std::uint32_t> slotBuffer_;   ///< slot -> buffer index, or kExternalFlag | port
    std::vector<std::uint32_t> slotChannels_;
    std::vector<bool> slotIsOutput_;          ///< external slot is a graph output (else input)
    std::vector<Step> steps_;
    std::vector<std::uint32_t> stepSlots_;
    std::vector<Ring> rings_;
    std::vector<Line> lines_;
    // Tasks: steps grouped by task (taskBegin_ has taskCount_ + 1 entries), scratch per task.
    std::uint32_t taskCount_ = 0;
    std::vector<std::uint32_t> taskBegin_;
    std::vector<std::uint32_t> taskSteps_;
    std::vector<std::uint32_t> nodeTask_;
    std::vector<Scratch> scratch_;
    rt::TaskSet tasks_;
    bool parallelisable_ = false;
    // The job: staged ports and a context that outlives the block.
    std::vector<audio::Buffer<float>> stagedInputs_;
    std::vector<audio::Buffer<float>> stagedOutputs_;
    std::vector<audio::View<const float>> stagedInputViews_;
    std::vector<audio::View<float>> stagedOutputViews_;
    std::vector<audio::View<float>> hostOutputViews_;
    ExecContext jobContext_{};
    PipelineLanes jobLanes_{nullptr};
};

} // namespace keel::graph
