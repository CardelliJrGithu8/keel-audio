#include <keel/graph/runtime.hpp>

#include <keel/audio/ops.hpp>

namespace keel::graph {

base::Status Runtime::configure(const Setup& setup) {
    setup_ = setup;
    if (setup_.nrt == nullptr) {
        setup_.nrt = nrt_;
    }
    if (hasPatch_ && registry_ != nullptr) {
        return setPatch(patch_, *registry_);
    }
    return base::Status::success();
}

base::Status Runtime::setPatch(const Patch& patch, const NodeRegistry& registry) {
    if (&patch != &patch_) {
        patch_ = patch;
    }
    registry_ = &registry;
    hasPatch_ = true;
    static_cast<void>(swap_.reclaim());
    CompileResult result = compile(patch_, registry, setup_);
    diagnostics_ = std::move(result.diagnostics);
    if (!result.ok()) {
        return base::makeError(base::Domain::Graph, 1, "graph: the patch did not compile (see Runtime::diagnostics)");
    }
    publishedLatency_ = result.plan->latency();
    std::unique_ptr<Plan> superseded = swap_.publish(std::move(result.plan));
    superseded.reset(); // never adopted: deleted here, on Control
    return base::Status::success();
}

std::string Runtime::describeActive() const {
    const Plan* plan = swap_.active();
    return plan != nullptr ? plan->describe() : std::string("plan: none\n");
}

namespace {

void runPlanTask(void* context, std::uint32_t task, std::uint32_t worker, rt::Realtime& rt) noexcept {
    static_cast<void>(worker); // scratch is per task, so any participant may run any task
    static_cast<Plan*>(context)->executeJobTask(task, &rt);
}

void clearOutputs(const ExecContext& context) noexcept {
    for (const audio::View<float>& output : context.outputs) {
        audio::clear(output.slice(0, context.frames));
    }
}

} // namespace

bool Runtime::process(ExecContext& context) noexcept {
    // The previous block's job still holds tasks on a stalled worker: the plan's buffers are
    // in use, so neither adoption (which retires the plan) nor another run may touch it.
    if (Plan* active = swap_.active(); active != nullptr && active->taskSet().busy() && active->taskSet().hasRunningTasks()) {
        clearOutputs(context);
        ++stalledBlocks_;
        return false;
    }
    Plan* plan = swap_.beginBlock();
    if (plan == nullptr) {
        clearOutputs(context);
        swap_.endBlock();
        return false;
    }
    const bool parallel = execution_ == Execution::Parallel && context.workers != nullptr && context.rt != nullptr &&
                          plan->parallelisable() && context.frames > 0;
    if (parallel) {
        plan->beginJob(context);
        const rt::Executor::Outcome outcome =
            executor_.run(plan->taskSet(), context.workers, rt::TaskFunction{&runPlanTask, plan}, *context.rt, context.budgetNanos);
        if (outcome == rt::Executor::Outcome::Completed) {
            plan->finishJob();
        } else {
            clearOutputs(context); // abandoned or skipped: the block is silent, the job finishes on the workers
        }
    } else if (plan->taskSet().beginSerial()) {
        // A job of its own, so a block abandoned earlier (its cancellation stands in the set until
        // the next job) does not leave every step returning early.
        plan->execute(context);
    } else {
        clearOutputs(context); // the previous job's participants would not leave
        ++stalledBlocks_;
    }
    swap_.endBlock();
    return true;
}

} // namespace keel::graph
