#pragma once

#include <keel/base/assert.hpp>
#include <keel/base/platform.hpp>
#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/rt/realtime.hpp>

#include <atomic>
#include <cstdint>
#include <span>
#include <vector>

// Tasks for one block, run by the audio thread with the help of workers (docs/MULTICORE.md,
// ADR-0009). A TaskSet is described on Control (tasks and the dependencies between them,
// arranged into levels: every task of a level depends only on earlier levels) and run per block:
// the participants claim the tasks of a level with one atomic counter, run them, and wait for
// the level to complete before the next one starts. The audio thread always participates and
// never blocks in the kernel: it spins for the block's remaining budget on tasks claimed by
// workers and abandons the block when the budget is spent (the workers finish the job on their
// own, and the set reports busy until they have). Abandonment is a result of the job, not of the
// participant that timed out: once any participant gave the job up, run() returns false to every
// participant, so nothing publishes a job a worker cut short. Output never depends on who ran
// a task: every task writes its own buffers and reductions happen in task order.
//
// Lifetime: a worker holds the set from the moment its source dispatched it (hold()) until it has
// left for good (release()), whether it ran the job, arrived after the job was over or never
// entered; busy() cannot see a worker the scheduler parked between taking the set's address and
// entering run(), holders() can. The set's owner keeps it alive while referenced(): the graph's
// retired plans wait in the retire lane until their set is free (Plan::releasable).
//
// Workers come from a WorkerSource: an own realtime pool (rt::WorkerPool) or a host thread pool
// (the CLAP adapter). The Executor applies the policy: serial when there is no source, when the
// source is not realtime-ready, or for a cooling period after an abandoned block.

namespace keel::rt {

/// One task body: `task` is the index in the set, `worker` the participant running it (0 is the
/// audio thread, workers count from 1 up to the source's workerCount(); use it to pick per-worker
/// scratch, which workerCount() + 1 slots hold), `rt` the running thread's token.
struct TaskFunction {
    void (*run)(void* context, std::uint32_t task, std::uint32_t worker, Realtime& rt) noexcept = nullptr;
    void* context = nullptr;
};

struct TaskEdge {
    std::uint32_t from = 0; ///< runs before
    std::uint32_t to = 0;   ///< runs after
};

class TaskSet {
public:
    static constexpr std::uint32_t kMaxLevels = 256;

    TaskSet() = default;
    ~TaskSet() { KEEL_ASSERT(!referenced()); } // a set never goes while a worker may still touch it
    TaskSet(const TaskSet&) = delete;
    TaskSet& operator=(const TaskSet&) = delete;

    // ---- Control ---------------------------------------------------------------------------------
    /// Describes `taskCount` tasks with `edges` between them; tasks are arranged into levels by
    /// the longest path from a source. InvalidArgument for a cycle or an index out of range.
    [[nodiscard]] base::Status configure(const base::NonRealtime& nrt, std::uint32_t taskCount, std::span<const TaskEdge> edges);

    [[nodiscard]] std::uint32_t taskCount() const noexcept { return taskCount_; }
    [[nodiscard]] std::uint32_t levelCount() const noexcept { return static_cast<std::uint32_t>(levels_.size()); }
    [[nodiscard]] std::uint32_t levelOf(std::uint32_t task) const noexcept { return task < taskLevel_.size() ? taskLevel_[task] : 0; }
    [[nodiscard]] std::uint32_t levelSize(std::uint32_t level) const noexcept { return level < levels_.size() ? levels_[level].count : 0; }
    /// The tasks of a level, in the order they are handed out.
    [[nodiscard]] std::span<const std::uint32_t> levelTasks(std::uint32_t level) const noexcept;

    // ---- Realtime --------------------------------------------------------------------------------
    /// True while a participant is inside run() or holds a claimed task: the previous block's
    /// job has not finished (a worker stalled). Nothing may reset the counters then.
    [[nodiscard]] bool busy() const noexcept KEEL_RT { return active_.load(std::memory_order_acquire) != 0; }
    /// Dispatched workers that have not left the set. A source counts its workers in with hold()
    /// before it wakes them; every worker calls release() as its last touch of the set, whether
    /// it ran the job, found it finished or never entered run().
    void hold(std::uint32_t workers) noexcept KEEL_RT { holders_.fetch_add(workers, std::memory_order_acq_rel); }
    void release() noexcept KEEL_RT { holders_.fetch_sub(1, std::memory_order_acq_rel); }
    [[nodiscard]] std::uint32_t holders() const noexcept KEEL_RT { return holders_.load(std::memory_order_acquire); }
    /// True while a participant is inside run() or a dispatched worker has not left: the set and
    /// what its job touches must stay alive; configure() refuses, a retired plan is not reclaimed.
    [[nodiscard]] bool referenced() const noexcept KEEL_RT { return busy() || holders() != 0; }
    /// True when a task is claimed but not completed.
    [[nodiscard]] bool hasRunningTasks() const noexcept KEEL_RT;
    /// True once a participant gave the job up (the audio thread's budget, or a worker's barrier
    /// deadline): the block's context is gone, so no further task of the job runs (participants
    /// mark them done and leave), a task already running checks this between its steps and stops
    /// touching anything but its own memory, and run() returns false to everyone. The next
    /// begin() or beginSerial() clears it.
    [[nodiscard]] bool abandoned() const noexcept KEEL_RT { return abandoned_.load(std::memory_order_acquire); }
    /// Starts a new job: marks the transition (participants of the previous job leave, late
    /// ones never enter), waits for them to be gone, resets the counters, stores the function and
    /// publishes the new job number. False when a participant had not left by `giveUpAtNanos` on
    /// the monotonic clock (the previous job is stuck): nothing was changed. 0 waits
    /// kDefaultEnterWaitNanos from the call. The wait is a time and not a number of spins (it was
    /// 200 000 until 2026-11-12): how long a spin lasts is the processor's business, and the same
    /// count was a fraction of a millisecond on one machine and most of ten on another. Audio
    /// thread only. The transition and a participant's entry into run() are sequentially
    /// consistent, so a late participant either sees the transition and leaves or is seen and
    /// waited for (task_set.cpp says why acquire and release are not enough).
    [[nodiscard]] bool begin(TaskFunction function, std::uint64_t giveUpAtNanos = 0) noexcept KEEL_RT;
    static constexpr std::uint64_t kDefaultEnterWaitNanos = 2'000'000;
    /// Starts a job the audio thread runs by itself outside run() (a serial block that does not go
    /// through the executor): the same transition as begin(), so late participants of the
    /// previous job leave and an abandoned job's cancellation is cleared, with no function. False
    /// when the previous job's participants would not leave: run nothing this block.
    [[nodiscard]] bool beginSerial() noexcept KEEL_RT { return begin(TaskFunction{}); }
    /// The current job's number (even; odd while a job starts). A participant runs only the
    /// job it was dispatched for, so a worker that wakes late for a finished job leaves at once
    /// instead of touching the next job's counters.
    [[nodiscard]] std::uint64_t job() const noexcept KEEL_RT { return job_.load(std::memory_order_acquire); }
    /// Runs as participant `worker` of job `job` until every level is complete or, when
    /// `deadlineNanos` is not 0, the monotonic clock passes it while waiting for other
    /// participants. False once the job was abandoned, by this participant or any other: the
    /// result is job-wide. Returns true at once when `job` is not the current job.
    bool run(std::uint32_t worker, Realtime& rt, std::uint64_t deadlineNanos, std::uint64_t job) noexcept; // runs product code: not effect-annotated
    /// Host-pool path: runs task `index` of `level` (the host hands out indices itself).
    void runIndexed(std::uint32_t level, std::uint32_t index, std::uint32_t worker, Realtime& rt) noexcept;
    /// Host-pool path: marks a level as handed out so run() only waits for its completion.
    void closeLevel(std::uint32_t level) noexcept KEEL_RT;
    [[nodiscard]] std::uint32_t completed(std::uint32_t level) const noexcept KEEL_RT;
    /// Tasks of a level handed out so far (may exceed the level's size by the participants that
    /// found it empty). Diagnostics.
    [[nodiscard]] std::uint32_t claimed(std::uint32_t level) const noexcept KEEL_RT;
    [[nodiscard]] std::uint32_t participants() const noexcept KEEL_RT { return active_.load(std::memory_order_acquire); }
    /// The block's function (the one begin() stored).
    [[nodiscard]] const TaskFunction& function() const noexcept KEEL_RT { return function_; }

private:
    struct Level {
        std::uint32_t start = 0; ///< index into order_
        std::uint32_t count = 0;
    };
    struct alignas(64) LevelState {
        std::atomic<std::uint32_t> next{0};
        std::atomic<std::uint32_t> done{0};
    };

    std::uint32_t taskCount_ = 0;
    std::vector<std::uint32_t> taskLevel_;
    std::vector<std::uint32_t> order_; ///< tasks grouped by level
    std::vector<Level> levels_;
    std::vector<LevelState> states_;
    std::atomic<std::uint32_t> active_{0};
    std::atomic<bool> abandoned_{false};
    alignas(KEEL_CACHE_LINE_SIZE) std::atomic<std::uint32_t> holders_{0}; ///< its own line: released as the participants leave
    std::atomic<std::uint64_t> job_{0};
    TaskFunction function_{};
};

/// Where workers come from (docs/MULTICORE.md §2).
class WorkerSource {
public:
    virtual ~WorkerSource() = default;
    /// Workers the source adds to the audio thread (0: none), and the largest `worker` index a
    /// task is run with.
    [[nodiscard]] virtual std::uint32_t workerCount() const noexcept = 0;
    /// True when every worker holds realtime scheduling (own pools) or the host runs the tasks on
    /// its own audio-grade threads (host pools). A source that is not ready is never dispatched.
    [[nodiscard]] virtual bool realtimeReady() const noexcept = 0;
    /// Starts the workers on `set` after its begin(). An own pool counts its workers into the set
    /// (TaskSet::hold), wakes them and returns at once (they run the set until it completes and
    /// release it as they leave); a host pool runs every level through the host, returning when
    /// the tasks have run. False: no help this block (the caller runs the set alone), also when
    /// a worker has not returned from the previously dispatched set yet.
    virtual bool dispatch(TaskSet& set, Realtime& rt) noexcept = 0;
};

/// The per-block policy around a TaskSet: serial or parallel, budget, fallback, statistics.
class Executor {
public:
    struct Stats {
        std::uint64_t blocks = 0;
        std::uint64_t parallelBlocks = 0;
        std::uint64_t serialBlocks = 0;
        std::uint64_t skippedBlocks = 0;   ///< the previous job was still running: nothing ran
        std::uint64_t abandonedBlocks = 0; ///< the budget passed while waiting for a worker
        std::uint64_t notReady = 0;        ///< blocks the source refused (a worker still held the previous set) or was not realtime-ready for
    };
    enum class Outcome : std::uint8_t {
        Completed,  ///< every task ran (serially or in parallel)
        Abandoned,  ///< the audio thread gave up waiting; the workers finish the job
        Skipped,    ///< the previous job was still busy; no task ran
    };

    /// Blocks run serially after an abandoned block before the source is tried again.
    void setCoolDownBlocks(std::uint32_t blocks) noexcept { coolDownBlocks_ = blocks; }
    [[nodiscard]] std::uint32_t coolDownBlocks() const noexcept { return coolDownBlocks_; }
    /// The default budget when the caller passes none.
    void setDefaultBudgetNanos(std::uint64_t nanos) noexcept { defaultBudgetNanos_ = nanos; }
    /// How long a block that has run every task waits for the workers it dispatched to leave the
    /// set, so that the next block finds the pool free. 0, the default, is an eighth of the block's
    /// budget; the budget itself always bounds it. The wait is a courtesy to the next block, paid
    /// for by this one: until 2026-11-12 it was the whole of the budget, on every block, whether
    /// the block had dispatched or not.
    void setLeaveWaitNanos(std::uint64_t nanos) noexcept { leaveWaitNanos_ = nanos; }
    [[nodiscard]] std::uint64_t leaveWaitNanos() const noexcept { return leaveWaitNanos_; }

    /// Runs `set` through `function`: serially when `source` is null, not ready, has no workers
    /// or a cool-down is in force; otherwise with the source's workers. `budgetNanos` bounds the
    /// audio thread's wait (0: the default budget): a quarter of it at most for the previous job's
    /// participants to leave before this job starts, all of it for this job's tasks, and what
    /// setLeaveWaitNanos() says for the workers to leave afterwards.
    Outcome run(TaskSet& set, WorkerSource* source, TaskFunction function, Realtime& rt, std::uint64_t budgetNanos) noexcept;

    [[nodiscard]] const Stats& stats() const noexcept { return stats_; }
    [[nodiscard]] bool coolingDown() const noexcept { return coolDownRemaining_ > 0; }
    void resetStats() noexcept { stats_ = Stats{}; }

private:
    Stats stats_{};
    std::uint32_t coolDownBlocks_ = 64;
    std::uint32_t coolDownRemaining_ = 0;
    std::uint64_t defaultBudgetNanos_ = 10'000'000; ///< 10 ms when the caller knows no budget
    std::uint64_t leaveWaitNanos_ = 0;              ///< 0: an eighth of the budget
};

} // namespace keel::rt
