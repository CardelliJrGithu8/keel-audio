#pragma once

#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/graph/compiler.hpp>
#include <keel/graph/patch.hpp>
#include <keel/graph/plan.hpp>
#include <keel/graph/plan_swap.hpp>
#include <keel/rt/task_set.hpp>

#include <memory>
#include <string>
#include <vector>

// What a product embeds to run graphs: the current Patch, the compile setup, the swap protocol
// and the realtime entry point. Control-side edits go through setPatch(), which compiles with
// the stored setup and publishes; the audio thread calls process() per block. Latency is the
// active plan's; a product reports changes to its host after the adoption it observes through
// latency() (Control reads the last published plan's value, which is the value once adopted).

namespace keel::graph {

class Runtime {
public:
    explicit Runtime(const base::NonRealtime& nrt, std::uint32_t retireCapacity = 8) : nrt_(&nrt), swap_(nrt, retireCapacity) {}

    // ---- Control ---------------------------------------------------------------------------------
    /// Stores the setup; recompiles and republishes the current patch when one is set.
    [[nodiscard]] base::Status configure(const Setup& setup);

    /// Compiles `patch` with the stored setup and publishes the plan. Diagnostics of a failed
    /// compile are kept in diagnostics(); the previous plan stays active.
    [[nodiscard]] base::Status setPatch(const Patch& patch, const NodeRegistry& registry);

    /// Deletes plans the realtime side has finished with (call from Control at any convenient time).
    std::uint32_t reclaim() noexcept { return swap_.reclaim(); }

    /// Deletes every plan; only while the realtime side is quiescent (after deactivation).
    void drain() noexcept {
        swap_.drain();
        publishedLatency_ = 0;
    }

    [[nodiscard]] const std::vector<std::string>& diagnostics() const noexcept { return diagnostics_; }
    [[nodiscard]] Frames latency() const noexcept { return publishedLatency_; }
    [[nodiscard]] const Patch& patch() const noexcept { return patch_; }
    [[nodiscard]] bool hasPatch() const noexcept { return hasPatch_; }
    [[nodiscard]] const Setup& setup() const noexcept { return setup_; }
    [[nodiscard]] PlanSwap& swap() noexcept { return swap_; }
    [[nodiscard]] std::string describeActive() const;

    /// Whether process() may hand tasks to the block's workers (docs/MULTICORE.md); Serial runs
    /// the plan on the audio thread whatever the block offers.
    enum class Execution : std::uint8_t { Serial, Parallel };
    void setExecution(Execution execution) noexcept { execution_ = execution; }
    [[nodiscard]] Execution execution() const noexcept { return execution_; }
    [[nodiscard]] rt::Executor& executor() noexcept { return executor_; }
    [[nodiscard]] const rt::Executor& executor() const noexcept { return executor_; }
    /// Blocks that found the active plan's previous job still running (a stalled worker) and
    /// emitted silence without adopting or running anything.
    [[nodiscard]] std::uint64_t stalledBlocks() const noexcept { return stalledBlocks_; }

    // ---- Realtime --------------------------------------------------------------------------------
    /// Adopts a pending plan at this boundary, executes the active one (or clears the outputs
    /// when there is none), and publishes the generation. With `context.workers`, a
    /// parallelisable plan runs through the executor; a block the executor could not complete
    /// (the audio thread's budget or a worker's barrier deadline passed) is emitted silent, and
    /// while the previous block's job is still running on a stalled worker nothing is adopted or
    /// run (silence, counted). A serial block starts a job of its own, so it runs whole after an
    /// abandoned one. Returns whether a plan ran.
    bool process(ExecContext& context) noexcept;

    /// Clears the active plan's signal state.
    void reset() noexcept {
        if (Plan* plan = swap_.active()) {
            plan->reset();
        }
    }

private:
    const base::NonRealtime* nrt_;
    PlanSwap swap_;
    Setup setup_{};
    Patch patch_;
    const NodeRegistry* registry_ = nullptr;
    bool hasPatch_ = false;
    Frames publishedLatency_ = 0;
    std::vector<std::string> diagnostics_;
    Execution execution_ = Execution::Parallel;
    rt::Executor executor_;
    std::uint64_t stalledBlocks_ = 0;
};

} // namespace keel::graph
