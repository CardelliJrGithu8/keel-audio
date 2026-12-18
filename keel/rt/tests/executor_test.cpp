// Task sets, the executor's policy and the own worker pool: levels from dependencies, every task
// runs once per block on whichever participant claimed it, results never depend on the worker
// count, a stalled worker costs the block but never blocks the audio thread, a worker's timeout
// abandons the job for every participant and comes when its pool's configuration says, a
// dispatched set is held until every worker has left, the pool activates only with realtime
// scheduling, and a wake cycle stays inside the realtime guard's rules. A worker serves a dispatch
// and honours a stop however late it first runs, a set dispatched before a stop is given back, a
// finished block waits a moment for its workers and not its budget, and a new job waits for a late
// participant by the clock.
//
// The test thread is a registered realtime thread while a RealtimeScope lives, and the harness's
// checks allocate, so every scope is confined to a block around the run and checked afterwards.

#include <keel/base/clock.hpp>
#include <keel/rt/scope.hpp>
#include <keel/rt/task_set.hpp>
#include <keel/rt/wake.hpp>
#include <keel/rt/testing/controlled_worker.hpp>
#include <keel/rt/worker_pool.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <thread>
#include <cstdint>
#include <vector>

using namespace keel;
using namespace keel::rt;

namespace {

/// Tasks that record who ran them and in which order relative to a global sequence, and write
/// a value into a task-owned slot.
struct Recorder {
    static constexpr std::uint32_t kMax = 64;
    std::atomic<std::uint32_t> sequence{0};
    std::array<std::atomic<std::uint32_t>, kMax> order{};
    std::array<std::atomic<std::uint32_t>, kMax> worker{};
    std::array<std::atomic<std::uint32_t>, kMax> runs{};
    std::array<float, kMax> results{};
    std::uint64_t spinNanos = 0;

    void reset() noexcept {
        sequence.store(0);
        for (std::uint32_t i = 0; i < kMax; ++i) {
            order[i].store(0);
            worker[i].store(0xFFFF);
            runs[i].store(0);
            results[i] = 0.0f;
        }
    }

    static void run(void* context, std::uint32_t task, std::uint32_t workerIndex, Realtime&) noexcept {
        auto* self = static_cast<Recorder*>(context);
        const std::uint32_t seq = self->sequence.fetch_add(1, std::memory_order_acq_rel);
        self->order[task].store(seq, std::memory_order_relaxed);
        self->worker[task].store(workerIndex, std::memory_order_relaxed);
        self->runs[task].fetch_add(1, std::memory_order_relaxed);
        float acc = 0.0f;
        for (std::uint32_t i = 0; i < 64; ++i) {
            acc += static_cast<float>((task + 1) * (i + 1)) * 0.001f;
        }
        self->results[task] = acc; // task-owned slot: no reduction across tasks
        if (self->spinNanos != 0) {
            const std::uint64_t start = base::monotonicNanos();
            while (base::monotonicNanos() - start < self->spinNanos) {
            }
        }
    }
    [[nodiscard]] TaskFunction function() noexcept { return TaskFunction{&Recorder::run, this}; }
};

/// A deadline no scheduler delay reaches, for a test whose subject is results rather than timing:
/// the audio thread's budget and the workers' barrier both get it, since either one passing
/// abandons a block (docs/TESTING.md, executor suites under load).
constexpr std::uint64_t kNoSchedulerDelayReaches = 60'000'000'000;

/// A diamond: 0 -> {1, 2, 3} -> 4, plus 5 independent.
base::Status configureDiamond(TaskSet& set, const base::NonRealtime& nrt) {
    const TaskEdge edges[] = {{0, 1}, {0, 2}, {0, 3}, {1, 4}, {2, 4}, {3, 4}};
    return set.configure(nrt, 6, edges);
}

/// One block inside a scope of its own.
Executor::Outcome runBlock(Executor& executor, RealtimeThreadContext& context, TaskSet& set, WorkerSource* source, TaskFunction fn,
                           std::uint64_t budget) noexcept {
    RealtimeScope scope(context);
    return executor.run(set, source, fn, scope.token(), budget);
}

/// Polls until `predicate` holds; false when `nanos` pass first.
template <class Predicate>
bool waitUntil(const base::NonRealtime& nrt, Predicate&& predicate, std::uint64_t nanos = 5'000'000'000) {
    const std::uint64_t start = base::monotonicNanos();
    while (!predicate()) {
        if (base::monotonicNanos() - start > nanos) {
            return false;
        }
        base::sleepMillis(nrt, 1);
    }
    return true;
}

/// The pool's start probe as a gate: a worker that has said it has started waits here, having looked
/// at nothing, until the test opens it. It stands in for a thread the system made and has not run.
struct StartGate {
    std::atomic<bool> open{false};
    std::atomic<std::uint32_t> waiting{0};
    std::atomic<bool> timedOut{false};
    static void afterStart(void* context, std::uint32_t) noexcept {
        auto* self = static_cast<StartGate*>(context);
        self->waiting.fetch_add(1, std::memory_order_acq_rel);
        if (!rt::testing::waitFor(self->open, 30'000'000'000)) {
            self->timedOut.store(true, std::memory_order_release);
        }
    }
};

WorkerPool::Config gatedConfig(StartGate& gate) noexcept {
    WorkerPool::Config config;
    config.workers = 1;
    config.priority = base::ThreadPriority::High;
    config.requireRealtime = false;
    config.afterStart = &StartGate::afterStart;
    config.afterStartContext = &gate;
    return config;
}

/// WorkerPool::stop() on a thread of its own, so that a test can see whether it returns. A pool whose
/// worker never wakes keeps stop() in its join for good; a test has to fail that, not hang in it.
struct Stopper {
    std::shared_ptr<std::atomic<bool>> done = std::make_shared<std::atomic<bool>>(false);
    std::thread thread;
    void start(WorkerPool* pool) {
        thread = std::thread([pool, flag = done]() {
            const base::NonRealtime own;
            pool->stop(own);
            flag->store(true, std::memory_order_release);
        });
    }
    /// True when stop() returned in time (the thread is then joined). False: the thread is let go,
    /// and the caller must leak the pool and whatever its worker may still touch.
    [[nodiscard]] bool finished(const base::NonRealtime& nrt, std::uint64_t nanos = 10'000'000'000) {
        const bool returned = waitUntil(nrt, [this]() { return done->load(std::memory_order_acquire); }, nanos);
        if (returned) {
            thread.join();
        } else {
            thread.detach();
        }
        return returned;
    }
};

} // namespace

KEEL_TEST(executor_levels_follow_the_longest_path) {
    const base::NonRealtime nrt;
    TaskSet set;
    KEEL_REQUIRE(configureDiamond(set, nrt).ok());
    KEEL_CHECK_EQ(set.taskCount(), 6u);
    KEEL_CHECK_EQ(set.levelCount(), 3u);
    KEEL_CHECK_EQ(set.levelOf(0), 0u);
    KEEL_CHECK_EQ(set.levelOf(1), 1u);
    KEEL_CHECK_EQ(set.levelOf(3), 1u);
    KEEL_CHECK_EQ(set.levelOf(4), 2u);
    KEEL_CHECK_EQ(set.levelOf(5), 0u);
    KEEL_CHECK_EQ(set.levelSize(0), 2u);
    KEEL_CHECK_EQ(set.levelSize(1), 3u);
    KEEL_CHECK_EQ(set.levelSize(2), 1u);
    KEEL_CHECK_EQ(set.levelTasks(1).size(), std::size_t{3});
    KEEL_CHECK_EQ(set.levelTasks(1)[0], 1u);
    // A cycle and a bad index are refused; an empty set is fine.
    TaskSet cyclic;
    const TaskEdge loop[] = {{0, 1}, {1, 0}};
    KEEL_CHECK(!cyclic.configure(nrt, 2, loop).ok());
    const TaskEdge bad[] = {{0, 7}};
    KEEL_CHECK(!cyclic.configure(nrt, 2, bad).ok());
    TaskSet empty;
    KEEL_CHECK(empty.configure(nrt, 0, {}).ok());
    KEEL_CHECK_EQ(empty.levelCount(), 0u);
}

KEEL_TEST(executor_runs_every_task_once_in_dependency_order_serially) {
    const base::NonRealtime nrt;
    RealtimeThreadContext context(nrt, RealtimeThreadContext::Config{});
    TaskSet set;
    KEEL_REQUIRE(configureDiamond(set, nrt).ok());
    Recorder recorder;
    recorder.reset();
    Executor executor;
    const Executor::Outcome outcome = runBlock(executor, context, set, nullptr, recorder.function(), 0);
    KEEL_CHECK(outcome == Executor::Outcome::Completed);
    for (std::uint32_t t = 0; t < 6; ++t) {
        KEEL_CHECK_EQ(recorder.runs[t].load(), 1u);
        KEEL_CHECK_EQ(recorder.worker[t].load(), 0u); // the audio thread ran everything
    }
    KEEL_CHECK(recorder.order[0].load() < recorder.order[1].load());
    KEEL_CHECK(recorder.order[1].load() < recorder.order[4].load());
    KEEL_CHECK(recorder.order[3].load() < recorder.order[4].load());
    KEEL_CHECK_EQ(executor.stats().serialBlocks, std::uint64_t{1});
    KEEL_CHECK_EQ(executor.stats().parallelBlocks, std::uint64_t{0});
    KEEL_CHECK(!set.busy());
    // A second block reuses the counters.
    recorder.reset();
    KEEL_CHECK(runBlock(executor, context, set, nullptr, recorder.function(), 0) == Executor::Outcome::Completed);
    KEEL_CHECK_EQ(recorder.runs[4].load(), 1u);
}

KEEL_TEST(executor_results_do_not_depend_on_the_worker_count) {
    const base::NonRealtime nrt;
    RealtimeThreadContext context(nrt, RealtimeThreadContext::Config{});
    // 24 tasks in 3 levels of 8, each spinning a little so workers get a share.
    std::vector<TaskEdge> edges;
    for (std::uint32_t i = 0; i < 8; ++i) {
        edges.push_back({i, 8 + i});
        edges.push_back({8 + i, 16 + i});
    }
    std::array<float, Recorder::kMax> reference{};
    bool haveReference = false;
    for (const std::uint32_t workers : {0u, 1u, 2u, 4u, 7u}) {
        TaskSet set;
        KEEL_REQUIRE(set.configure(nrt, 24, edges).ok());
        Recorder recorder;
        recorder.spinNanos = 20000;
        WorkerPool pool(nrt);
        WorkerPool::Config config;
        config.workers = workers == 0 ? 1 : workers;
        config.priority = base::ThreadPriority::High; // the test machine may refuse MMCSS to a test
        config.requireRealtime = false;
        // Deadlines no scheduler delay reaches, on both sides: this test is about results, and the
        // deadlines' own behaviour has tests of its own (the 2 and 5 ms cases below). With a 50 ms
        // budget it failed once on A Moment In Time's gate on 2026-09-24 with two other gates
        // running: a block abandoned, the rest skipped, every run count 0 - the executor doing its
        // job under load. A 5 s budget alone left the workers' barrier: with the test process
        // starved (BelowNormal under 64 CPU burners) it failed 1 run in 16 on 2026-10-01, the last
        // level never run. Which deadline passed was not instrumented here; under the same load the
        // convolver's instrumented runs lost the audio thread for 2.3 to 2.6 s at a time while it
        // held a task, and every time a worker gave the job up at its default 500 ms barrier.
        config.barrierNanos = kNoSchedulerDelayReaches;
        if (workers > 0) {
            KEEL_REQUIRE(pool.start(nrt, config).ok());
            KEEL_CHECK(pool.realtimeReady());
        }
        Executor executor;
        std::uint32_t ranOnWorkers = 0;
        for (int block = 0; block < 20; ++block) {
            recorder.reset();
            const Executor::Outcome outcome =
                runBlock(executor, context, set, workers > 0 ? &pool : nullptr, recorder.function(), kNoSchedulerDelayReaches);
            KEEL_CHECK(outcome == Executor::Outcome::Completed);
            for (std::uint32_t t = 0; t < 24; ++t) {
                KEEL_CHECK_EQ(recorder.runs[t].load(), 1u);
                if (recorder.worker[t].load() != 0) {
                    ++ranOnWorkers;
                }
            }
            // Dependencies held: every level-1 task after its level-0 task, level 2 after level 1.
            for (std::uint32_t i = 0; i < 8; ++i) {
                KEEL_CHECK(recorder.order[i].load() < recorder.order[8 + i].load());
                KEEL_CHECK(recorder.order[8 + i].load() < recorder.order[16 + i].load());
            }
            if (!haveReference) {
                reference = recorder.results;
                haveReference = true;
            } else {
                for (std::uint32_t t = 0; t < 24; ++t) {
                    KEEL_CHECK(recorder.results[t] == reference[t]);
                }
            }
        }
        if (workers > 0) {
            KEEL_CHECK(executor.stats().parallelBlocks == 20);
            KEEL_CHECK(ranOnWorkers > 0); // the workers took part
            KEEL_CHECK(pool.wakes() == 20);
            pool.stop(nrt);
        } else {
            KEEL_CHECK(executor.stats().serialBlocks == 20);
            KEEL_CHECK_EQ(ranOnWorkers, 0u);
        }
    }
}

KEEL_TEST(executor_activation_rule_and_host_style_indexed_runs) {
    const base::NonRealtime nrt;
    RealtimeThreadContext context(nrt, RealtimeThreadContext::Config{});
    TaskSet set;
    KEEL_REQUIRE(configureDiamond(set, nrt).ok());
    Recorder recorder;
    Executor executor;
    // A pool that must have realtime scheduling but was started with normal priority is not
    // ready: the executor runs serially and counts it.
    {
        WorkerPool pool(nrt);
        WorkerPool::Config config;
        config.workers = 2;
        config.priority = base::ThreadPriority::Normal;
        config.requireRealtime = true;
        KEEL_REQUIRE(pool.start(nrt, config).ok());
        KEEL_CHECK(!pool.realtimeReady());
        KEEL_CHECK(!pool.readyStatus().ok());
        recorder.reset();
        KEEL_CHECK(runBlock(executor, context, set, &pool, recorder.function(), 0) == Executor::Outcome::Completed);
        KEEL_CHECK_EQ(executor.stats().notReady, std::uint64_t{1});
        KEEL_CHECK_EQ(executor.stats().serialBlocks, std::uint64_t{1});
        for (std::uint32_t t = 0; t < 6; ++t) {
            KEEL_CHECK_EQ(recorder.worker[t].load(), 0u);
        }
        pool.stop(nrt);
    }
    // A host-style source runs each level's tasks by index and closes the level.
    struct HostStyle final : WorkerSource {
        std::uint32_t levelsRun = 0;
        [[nodiscard]] std::uint32_t workerCount() const noexcept override { return 1; }
        [[nodiscard]] bool realtimeReady() const noexcept override { return true; }
        bool dispatch(TaskSet& s, Realtime& rt) noexcept override {
            for (std::uint32_t level = 0; level < s.levelCount(); ++level) {
                for (std::uint32_t i = 0; i < s.levelSize(level); ++i) {
                    s.runIndexed(level, i, 1, rt); // "the host's thread"
                }
                s.closeLevel(level);
                ++levelsRun;
            }
            return true;
        }
    } host;
    recorder.reset();
    KEEL_CHECK(runBlock(executor, context, set, &host, recorder.function(), 0) == Executor::Outcome::Completed);
    KEEL_CHECK_EQ(host.levelsRun, 3u);
    KEEL_CHECK_EQ(executor.stats().parallelBlocks, std::uint64_t{1});
    for (std::uint32_t t = 0; t < 6; ++t) {
        KEEL_CHECK_EQ(recorder.runs[t].load(), 1u);
        KEEL_CHECK_EQ(recorder.worker[t].load(), 1u);
    }
    KEEL_CHECK(recorder.order[0].load() < recorder.order[4].load());
}

KEEL_TEST(executor_abandons_a_block_when_a_worker_stalls_and_recovers) {
    const base::NonRealtime nrt;
    RealtimeThreadContext context(nrt, RealtimeThreadContext::Config{});
    // Tasks 0 and 1 share a level; task 2 follows both. When the worker claims task 1 it stalls
    // until released; the audio thread, on task 0, gives the worker time to claim it.
    struct Stall {
        std::atomic<bool> release{false};
        std::atomic<std::uint32_t> runs[3]{};
        std::atomic<std::uint32_t> stalledOn{0};
        static void run(void* context, std::uint32_t task, std::uint32_t worker, Realtime&) noexcept {
            auto* self = static_cast<Stall*>(context);
            if (task == 0 && worker == 0) {
                const std::uint64_t start = base::monotonicNanos();
                while (self->stalledOn.load(std::memory_order_acquire) == 0 && base::monotonicNanos() - start < 100'000'000) {
                    spinPause();
                }
            }
            if (task == 1 && worker != 0) {
                self->stalledOn.store(worker, std::memory_order_release);
                while (!self->release.load(std::memory_order_acquire)) {
                    spinPause();
                }
            }
            self->runs[task].fetch_add(1, std::memory_order_acq_rel);
        }
    } stall;
    TaskSet set;
    const TaskEdge edges[] = {{0, 2}, {1, 2}};
    KEEL_REQUIRE(set.configure(nrt, 3, edges).ok());
    WorkerPool pool(nrt);
    WorkerPool::Config config;
    config.workers = 1;
    config.priority = base::ThreadPriority::High;
    config.requireRealtime = false;
    KEEL_REQUIRE(pool.start(nrt, config).ok());
    Executor executor;
    executor.setCoolDownBlocks(2);
    const TaskFunction fn{&Stall::run, &stall};
    // Which participant claims which level-0 task is a race; retry until the worker took task 1.
    Executor::Outcome outcome = Executor::Outcome::Completed;
    int attempts = 0;
    while (stall.stalledOn.load() == 0 && attempts < 200) {
        outcome = runBlock(executor, context, set, &pool, fn, 2'000'000); // 2 ms budget
        ++attempts;
        if (stall.stalledOn.load() == 0) {
            KEEL_CHECK(outcome == Executor::Outcome::Completed); // the audio thread ran task 1 itself
            stall.runs[0].store(0);
            stall.runs[1].store(0);
            stall.runs[2].store(0);
        }
    }
    KEEL_REQUIRE(stall.stalledOn.load() == 1);
    KEEL_CHECK(outcome == Executor::Outcome::Abandoned); // the budget passed with task 1 held
    KEEL_CHECK_EQ(executor.stats().abandonedBlocks, std::uint64_t{1});
    KEEL_CHECK(set.busy());
    KEEL_CHECK(set.hasRunningTasks());
    KEEL_CHECK(executor.coolingDown());
    // While the worker holds the task nothing runs: the block is skipped, not blocked.
    {
        const std::uint64_t start = base::monotonicNanos();
        const Executor::Outcome skipped = runBlock(executor, context, set, &pool, fn, 2'000'000);
        const std::uint64_t took = base::monotonicNanos() - start;
        KEEL_CHECK(skipped == Executor::Outcome::Skipped);
        KEEL_CHECK(took < 50'000'000);
    }
    KEEL_CHECK_EQ(stall.runs[2].load(), 0u);
    // Release the worker: it finishes task 1, skips task 2 (the block's context is gone once a
    // block is abandoned) and the set clears.
    KEEL_CHECK(set.abandoned());
    stall.release.store(true, std::memory_order_release);
    const std::uint64_t waitStart = base::monotonicNanos();
    while (set.busy() && base::monotonicNanos() - waitStart < 2'000'000'000) {
        base::sleepMillis(nrt, 1);
    }
    KEEL_CHECK(!set.busy());
    KEEL_CHECK_EQ(stall.runs[1].load(), 1u);
    KEEL_CHECK_EQ(stall.runs[2].load(), 0u);
    // The cool-down runs the next blocks serially, then the pool is used again.
    for (int i = 0; i < 2; ++i) {
        KEEL_CHECK(runBlock(executor, context, set, &pool, fn, 2'000'000) == Executor::Outcome::Completed);
    }
    KEEL_CHECK(!executor.coolingDown());
    KEEL_CHECK_EQ(executor.stats().serialBlocks, std::uint64_t{2});
    KEEL_CHECK(runBlock(executor, context, set, &pool, fn, 20'000'000) == Executor::Outcome::Completed);
    KEEL_CHECK(executor.stats().parallelBlocks >= 2);
    pool.stop(nrt);
}

KEEL_TEST(executor_a_worker_timeout_abandons_the_job_for_every_participant) {
    // Tasks 0 and 1 share a level, task 2 follows both. The audio thread holds task 0 until the
    // worker, done with task 1, has timed out at the barrier and marked the job abandoned. The
    // audio thread then finds task 2 cancelled: the job is abandoned for it too, so the executor
    // reports the miss and nothing downstream publishes a half-rendered block.
    const base::NonRealtime nrt;
    RealtimeThreadContext context(nrt, RealtimeThreadContext::Config{});
    struct Slow {
        std::atomic<bool> entered{false};
        const std::atomic<bool>* workerReturned = nullptr;
        std::atomic<bool> timedOut{false};
        std::atomic<std::uint32_t> runs[3]{};
        static void run(void* data, std::uint32_t task, std::uint32_t, Realtime&) noexcept {
            auto* self = static_cast<Slow*>(data);
            self->runs[task].fetch_add(1, std::memory_order_acq_rel);
            if (task == 0) {
                self->entered.store(true, std::memory_order_release);
                if (!rt::testing::waitFor(*self->workerReturned)) {
                    self->timedOut.store(true, std::memory_order_release);
                }
            }
        }
    } slow;
    TaskSet set;
    const TaskEdge edges[] = {{0, 2}, {1, 2}};
    KEEL_REQUIRE(set.configure(nrt, 3, edges).ok());
    rt::testing::ControlledWorker::Gates gates;
    gates.beforeRun = &slow.entered; // the worker enters once the audio thread holds task 0
    gates.barrierNanos = 2'000'000;  // and gives task 0 up after 2 ms at the barrier
    rt::testing::ControlledWorker worker(nrt, gates);
    slow.workerReturned = &worker.returned();
    Executor executor;
    const TaskFunction fn{&Slow::run, &slow};
    const Executor::Outcome outcome = runBlock(executor, context, set, &worker, fn, 100'000'000);
    worker.join();
    KEEL_REQUIRE(!worker.gateFailed() && !slow.timedOut.load());
    KEEL_CHECK(!worker.completed());
    KEEL_CHECK(set.abandoned());
    KEEL_CHECK_EQ(slow.runs[0].load(), 1u);
    KEEL_CHECK_EQ(slow.runs[1].load(), 1u);
    KEEL_CHECK_EQ(slow.runs[2].load(), 0u);
    KEEL_CHECK(outcome == Executor::Outcome::Abandoned);
    KEEL_CHECK_EQ(executor.stats().abandonedBlocks, std::uint64_t{1});
    KEEL_CHECK(executor.coolingDown());
    KEEL_CHECK(!set.referenced());
    // The next job clears the cancellation: the cool-down block runs serially and whole.
    KEEL_CHECK(runBlock(executor, context, set, &worker, fn, 100'000'000) == Executor::Outcome::Completed);
    KEEL_CHECK(!set.abandoned());
    KEEL_CHECK_EQ(slow.runs[2].load(), 1u);
}

KEEL_TEST(executor_a_pool_worker_waits_at_a_barrier_as_long_as_its_config_says) {
    // Tasks 0 and 1 share a level and task 2 follows both. The audio thread claims task 0, the
    // level's first; the pool's probe lets the worker in only then, so the worker runs task 1, and
    // the audio thread holds task 0 on from the moment task 1 has run. The audio thread's budget is
    // never reached, so only the worker's barrier can give the job up: set to 5 ms it gives up a
    // 200 ms hold, and raised it waits out a 600 ms hold, longer than the default barrier - the
    // case a test about results relies on when the scheduler starves its audio thread. Both holds
    // sit either side of the default 500 ms, so a pool that ignored its setting fails both ways.
    struct Hold {
        std::uint64_t holdNanos = 0;
        std::atomic<bool> holding{false};
        std::atomic<bool> workerRanTask1{false};
        std::atomic<bool> gateFailed{false};
        std::atomic<std::uint32_t> runs[3]{};
        static void run(void* context, std::uint32_t task, std::uint32_t worker, Realtime&) noexcept {
            auto* self = static_cast<Hold*>(context);
            self->runs[task].fetch_add(1, std::memory_order_acq_rel);
            if (task == 1 && worker != 0) {
                self->workerRanTask1.store(true, std::memory_order_release);
            }
            if (task == 0 && worker == 0) {
                self->holding.store(true, std::memory_order_release);
                if (!rt::testing::waitFor(self->workerRanTask1, kNoSchedulerDelayReaches)) {
                    self->gateFailed.store(true, std::memory_order_release);
                }
                const std::uint64_t start = base::monotonicNanos();
                while (base::monotonicNanos() - start < self->holdNanos) {
                    spinPause();
                }
            }
        }
        static bool beforeRun(void* context, TaskSet&, std::uint32_t) noexcept {
            auto* self = static_cast<Hold*>(context);
            if (!rt::testing::waitFor(self->holding, kNoSchedulerDelayReaches)) {
                self->gateFailed.store(true, std::memory_order_release);
            }
            return true;
        }
    };
    const base::NonRealtime nrt;
    RealtimeThreadContext context(nrt, RealtimeThreadContext::Config{});
    const TaskEdge edges[] = {{0, 2}, {1, 2}};
    for (const bool raised : {false, true}) {
        TaskSet set;
        KEEL_REQUIRE(set.configure(nrt, 3, edges).ok());
        Hold hold;
        hold.holdNanos = raised ? 600'000'000 : 200'000'000;
        WorkerPool pool(nrt);
        WorkerPool::Config config;
        config.workers = 1;
        config.priority = base::ThreadPriority::High;
        config.requireRealtime = false;
        config.barrierNanos = raised ? kNoSchedulerDelayReaches : 5'000'000;
        config.beforeRun = &Hold::beforeRun;
        config.beforeRunContext = &hold;
        KEEL_REQUIRE(pool.start(nrt, config).ok());
        Executor executor;
        const Executor::Outcome outcome = runBlock(executor, context, set, &pool, TaskFunction{&Hold::run, &hold}, kNoSchedulerDelayReaches);
        pool.stop(nrt);
        KEEL_REQUIRE(!hold.gateFailed.load());
        KEEL_CHECK_EQ(hold.runs[0].load(), 1u);
        KEEL_CHECK_EQ(hold.runs[1].load(), 1u);
        if (raised) {
            KEEL_CHECK(outcome == Executor::Outcome::Completed);
            KEEL_CHECK_EQ(hold.runs[2].load(), 1u);
            KEEL_CHECK(!set.abandoned());
        } else {
            KEEL_CHECK(outcome == Executor::Outcome::Abandoned); // the worker gave it up; the audio thread's budget never passed
            KEEL_CHECK_EQ(hold.runs[2].load(), 0u);
            KEEL_CHECK(set.abandoned());
        }
        KEEL_CHECK(!set.referenced());
    }
    // 0 asks for the default, and a value past the most is held to it.
    for (const std::uint64_t asked : {std::uint64_t{0}, ~std::uint64_t{0}}) {
        WorkerPool pool(nrt);
        WorkerPool::Config config;
        config.workers = 1;
        config.priority = base::ThreadPriority::High;
        config.requireRealtime = false;
        config.barrierNanos = asked;
        KEEL_REQUIRE(pool.start(nrt, config).ok());
        KEEL_CHECK_EQ(pool.barrierNanos(), (asked == 0 ? WorkerPool::Config{}.barrierNanos : WorkerPool::kMaxBarrierNanos));
        pool.stop(nrt);
    }
    KEEL_CHECK_EQ(WorkerPool::Config{}.barrierNanos, std::uint64_t{500'000'000});
}

KEEL_TEST(executor_the_pool_holds_a_dispatched_set_until_every_worker_leaves) {
    // A worker the scheduler parks between taking the set's address and entering run() is no
    // participant yet, so the audio thread completes the job alone. The set still counts the
    // worker: it is held, configure() refuses it, and the pool dispatches nothing else until the
    // worker has left. The pool's probe stands in for the scheduler.
    struct Probe {
        std::atomic<TaskSet*> held{nullptr};
        std::atomic<bool> release{false};
        std::atomic<bool> timedOut{false};
        static bool beforeRun(void* context, TaskSet& set, std::uint32_t) noexcept {
            auto* self = static_cast<Probe*>(context);
            self->held.store(&set, std::memory_order_release);
            if (!rt::testing::waitFor(self->release, 10'000'000'000)) {
                self->timedOut.store(true, std::memory_order_release);
            }
            return true; // enters run() late: the job is over, it leaves at once
        }
    } probe;
    const base::NonRealtime nrt;
    RealtimeThreadContext context(nrt, RealtimeThreadContext::Config{});
    TaskSet set;
    KEEL_REQUIRE(set.configure(nrt, 4, {}).ok());
    Recorder recorder;
    WorkerPool pool(nrt);
    WorkerPool::Config config;
    config.workers = 1;
    config.priority = base::ThreadPriority::High;
    config.requireRealtime = false;
    config.beforeRun = &Probe::beforeRun;
    config.beforeRunContext = &probe;
    KEEL_REQUIRE(pool.start(nrt, config).ok());
    Executor executor;
    recorder.reset();
    KEEL_CHECK(runBlock(executor, context, set, &pool, recorder.function(), 5'000'000) == Executor::Outcome::Completed); // alone, within the budget
    KEEL_CHECK_EQ(recorder.runs[3].load(), 1u);
    const std::uint64_t waitStart = base::monotonicNanos();
    while (probe.held.load(std::memory_order_acquire) == nullptr && base::monotonicNanos() - waitStart < 2'000'000'000) {
        base::sleepMillis(nrt, 1);
    }
    KEEL_REQUIRE(probe.held.load() == &set);
    KEEL_CHECK(!set.busy());
    KEEL_CHECK_EQ(set.holders(), 1u);
    KEEL_CHECK(set.referenced());
    KEEL_CHECK_EQ(pool.outstanding(), 1u);
    KEEL_CHECK(!set.configure(nrt, 2, {}).ok()); // refused while held
    // The next block gets no workers: the pool refuses, the executor runs serially and counts it.
    recorder.reset();
    KEEL_CHECK(runBlock(executor, context, set, &pool, recorder.function(), 5'000'000) == Executor::Outcome::Completed);
    KEEL_CHECK_EQ(executor.stats().notReady, std::uint64_t{1});
    KEEL_CHECK_EQ(executor.stats().serialBlocks, std::uint64_t{1});
    KEEL_CHECK_EQ(pool.wakes(), std::uint64_t{1});
    KEEL_CHECK_EQ(recorder.worker[3].load(), 0u);
    // The worker resumes, enters the set for a job long over, leaves and releases it.
    probe.release.store(true, std::memory_order_release);
    const std::uint64_t releaseStart = base::monotonicNanos();
    while ((set.referenced() || pool.outstanding() != 0) && base::monotonicNanos() - releaseStart < 2'000'000'000) {
        base::sleepMillis(nrt, 1);
    }
    KEEL_CHECK(!set.referenced());
    KEEL_CHECK_EQ(pool.outstanding(), 0u);
    KEEL_CHECK_EQ(pool.jobsRun(0), std::uint64_t{1});
    recorder.reset();
    KEEL_CHECK(runBlock(executor, context, set, &pool, recorder.function(), 20'000'000) == Executor::Outcome::Completed);
    KEEL_CHECK_EQ(pool.wakes(), std::uint64_t{2});
    KEEL_CHECK_EQ(executor.stats().parallelBlocks, std::uint64_t{2});
    pool.stop(nrt);
    KEEL_CHECK(!probe.timedOut.load());
    KEEL_CHECK(!set.referenced());
}

KEEL_TEST(executor_a_worker_serves_a_dispatch_made_before_it_first_ran) {
    // A thread may first run long after it was made. A dispatch in between is one the worker has
    // not served: it counts from before its thread existed, not from what it finds. Counting from
    // what it found, it parked on a pool that counted it out for good and took no other set.
    StartGate gate;
    const base::NonRealtime nrt;
    RealtimeThreadContext context(nrt, RealtimeThreadContext::Config{});
    TaskSet set;
    KEEL_REQUIRE(set.configure(nrt, 4, {}).ok());
    Recorder recorder;
    WorkerPool pool(nrt);
    KEEL_REQUIRE(pool.start(nrt, gatedConfig(gate)).ok());
    KEEL_REQUIRE(waitUntil(nrt, [&]() { return gate.waiting.load() == 1; }));
    Executor executor;
    executor.setLeaveWaitNanos(1'000'000);
    recorder.reset();
    KEEL_CHECK(runBlock(executor, context, set, &pool, recorder.function(), kNoSchedulerDelayReaches) == Executor::Outcome::Completed);
    KEEL_CHECK_EQ(recorder.runs[3].load(), 1u); // alone
    KEEL_CHECK_EQ(pool.wakes(), std::uint64_t{1});
    KEEL_CHECK_EQ(pool.outstanding(), 1u);
    KEEL_CHECK(set.referenced());
    gate.open.store(true, std::memory_order_release);
    const bool served = waitUntil(nrt, [&]() { return !set.referenced() && pool.outstanding() == 0; });
    KEEL_CHECK(served);
    std::printf("  a worker held before its first look: dispatch served %s, %u outstanding, %u holder(s)\n", served ? "yes" : "NO",
                pool.outstanding(), set.holders());
    // And the pool helps again.
    recorder.reset();
    KEEL_CHECK(runBlock(executor, context, set, &pool, recorder.function(), kNoSchedulerDelayReaches) == Executor::Outcome::Completed);
    KEEL_CHECK_EQ(pool.wakes(), std::uint64_t{2});
    KEEL_CHECK_EQ(executor.stats().notReady, std::uint64_t{0});
    pool.stop(nrt);
    KEEL_CHECK(!gate.timedOut.load());
    KEEL_CHECK(!set.referenced());
}

KEEL_TEST(executor_a_pool_stops_though_its_worker_has_looked_at_nothing_yet) {
    // stop() before a worker's first look: the worker must find the stop when it does look. It used
    // to take the epoch it found - stop()'s bump already in it - and wait for a change that never
    // came, with stop() in its join. start()'s own failure path is where that is likely: it stops
    // the workers it has just made. On failure the pool is leaked on purpose: its worker never wakes.
    auto* gate = new StartGate;
    const base::NonRealtime nrt;
    auto* pool = new WorkerPool(nrt);
    KEEL_REQUIRE(pool->start(nrt, gatedConfig(*gate)).ok());
    KEEL_REQUIRE(waitUntil(nrt, [&]() { return gate->waiting.load() == 1; }));
    Stopper stopper;
    stopper.start(pool);
    KEEL_CHECK(waitUntil(nrt, [&]() { return !pool->realtimeReady(); })); // stop() has asked
    base::sleepMillis(nrt, 20);                                               // and has woken whoever was listening
    gate->open.store(true, std::memory_order_release);
    const bool returned = stopper.finished(nrt);
    KEEL_CHECK(returned);
    std::printf("  stop() before a worker's first look: returned %s\n", returned ? "yes" : "NO (pool leaked)");
    if (returned) {
        KEEL_CHECK(!pool->running());
        KEEL_CHECK(!gate->timedOut.load());
        delete pool;
        delete gate;
    }
}

KEEL_TEST(executor_a_set_dispatched_before_a_stop_is_given_back) {
    // The last block before a stop dispatched, and its worker has not woken when the stop comes. The
    // worker serves the dispatch before it honours the stop: it used to return on the stop first,
    // and the set stayed held for good - configure() refused it and its plans were never reclaimed.
    auto* gate = new StartGate;
    auto* set = new TaskSet;
    const base::NonRealtime nrt;
    RealtimeThreadContext context(nrt, RealtimeThreadContext::Config{});
    KEEL_REQUIRE(set->configure(nrt, 4, {}).ok());
    Recorder recorder;
    auto* pool = new WorkerPool(nrt);
    KEEL_REQUIRE(pool->start(nrt, gatedConfig(*gate)).ok());
    KEEL_REQUIRE(waitUntil(nrt, [&]() { return gate->waiting.load() == 1; }));
    Executor executor;
    executor.setLeaveWaitNanos(1'000'000);
    recorder.reset();
    KEEL_CHECK(runBlock(executor, context, *set, pool, recorder.function(), kNoSchedulerDelayReaches) == Executor::Outcome::Completed);
    KEEL_CHECK_EQ(pool->outstanding(), 1u);
    KEEL_CHECK_EQ(set->holders(), 1u);
    Stopper stopper;
    stopper.start(pool);
    KEEL_CHECK(waitUntil(nrt, [&]() { return !pool->realtimeReady(); }));
    base::sleepMillis(nrt, 20);
    gate->open.store(true, std::memory_order_release);
    const bool returned = stopper.finished(nrt);
    KEEL_CHECK(returned);
    std::printf("  a dispatch, then a stop, then the worker's first look: stop() returned %s, %u holder(s) left\n",
                returned ? "yes" : "NO (pool leaked)", set->holders());
    if (returned) {
        KEEL_CHECK_EQ(set->holders(), 0u);
        KEEL_CHECK(!set->referenced());
        KEEL_CHECK(set->configure(nrt, 2, {}).ok()); // free to be made again
        KEEL_CHECK(!gate->timedOut.load());
        delete pool;
        delete set;
        delete gate;
    }
}

KEEL_TEST(executor_a_finished_block_gives_its_workers_a_moment_and_not_its_budget) {
    // A block whose tasks have all run waits for the workers it dispatched to leave the set, so the
    // next block finds the pool free. The wait is an eighth of the budget unless the executor is
    // told otherwise, never more than the budget, and only for a block that dispatched. It was the
    // whole budget on every block: one worker the scheduler held made every block return a block
    // late, the serial ones too, with its output ready all along. The pool's probe holds the worker.
    // The budgets are seconds so that no scheduler delay decides a comparison (docs/TESTING.md).
    struct Probe {
        std::atomic<bool> release{false};
        std::atomic<bool> timedOut{false};
        static bool beforeRun(void* context, TaskSet&, std::uint32_t) noexcept {
            auto* self = static_cast<Probe*>(context);
            if (!rt::testing::waitFor(self->release, 60'000'000'000)) {
                self->timedOut.store(true, std::memory_order_release);
            }
            return true;
        }
    } probe;
    const base::NonRealtime nrt;
    RealtimeThreadContext context(nrt, RealtimeThreadContext::Config{});
    TaskSet set;
    KEEL_REQUIRE(set.configure(nrt, 4, {}).ok());
    Recorder recorder;
    WorkerPool pool(nrt);
    WorkerPool::Config config;
    config.workers = 1;
    config.priority = base::ThreadPriority::High;
    config.requireRealtime = false;
    config.beforeRun = &Probe::beforeRun;
    config.beforeRunContext = &probe;
    KEEL_REQUIRE(pool.start(nrt, config).ok());
    Executor executor;
    KEEL_CHECK_EQ(executor.leaveWaitNanos(), std::uint64_t{0});
    Executor::Outcome outcome = Executor::Outcome::Skipped;
    const auto timed = [&](std::uint64_t budget) {
        recorder.reset();
        const std::uint64_t start = base::monotonicNanos();
        outcome = runBlock(executor, context, set, &pool, recorder.function(), budget);
        return base::monotonicNanos() - start;
    };
    const auto workerLeaves = [&]() {
        probe.release.store(true, std::memory_order_release);
        const bool left = waitUntil(nrt, [&]() { return !set.referenced() && pool.outstanding() == 0; });
        probe.release.store(false, std::memory_order_release);
        return left;
    };
    // 1. Dispatched, the worker held on its way in: an eighth of an 8 s budget.
    const std::uint64_t dispatched = timed(8'000'000'000);
    KEEL_CHECK(outcome == Executor::Outcome::Completed);
    KEEL_CHECK_EQ(recorder.runs[3].load(), 1u);
    KEEL_CHECK_EQ(pool.outstanding(), 1u);
    KEEL_CHECK(dispatched >= 1'000'000'000);
    KEEL_CHECK(dispatched < 4'000'000'000);
    // 2. The next block: the pool refuses it, so it dispatched nothing and waits for nobody - not
    // even the eighth, which is 2 s of this budget.
    const std::uint64_t serial = timed(16'000'000'000);
    KEEL_CHECK(outcome == Executor::Outcome::Completed);
    KEEL_CHECK_EQ(executor.stats().notReady, std::uint64_t{1});
    KEEL_CHECK(serial < 1'000'000'000);
    KEEL_REQUIRE(workerLeaves());
    // 3. The moment is what the executor was told: 50 ms of a 32 s budget, whose eighth is 4 s.
    executor.setLeaveWaitNanos(50'000'000);
    const std::uint64_t told = timed(32'000'000'000);
    KEEL_CHECK(outcome == Executor::Outcome::Completed);
    KEEL_CHECK_EQ(pool.outstanding(), 1u);
    KEEL_CHECK(told >= 50'000'000);
    KEEL_CHECK(told < 3'000'000'000);
    KEEL_REQUIRE(workerLeaves());
    // 4. And the budget bounds it whatever it was told: 60 s asked of a 0.4 s budget.
    executor.setLeaveWaitNanos(60'000'000'000);
    const std::uint64_t bounded = timed(400'000'000);
    KEEL_CHECK(outcome == Executor::Outcome::Completed);
    KEEL_CHECK(bounded < 20'000'000'000);
    std::printf("  a finished block waited %.3f s of an 8 s budget for a held worker; the serial block after it %.6f s of 16 s;\n"
                "  told 50 ms of a 32 s budget %.3f s; told 60 s of a 0.4 s budget %.3f s\n",
                static_cast<double>(dispatched) * 1e-9, static_cast<double>(serial) * 1e-9, static_cast<double>(told) * 1e-9,
                static_cast<double>(bounded) * 1e-9);
    KEEL_CHECK(workerLeaves());
    pool.stop(nrt);
    KEEL_CHECK(!probe.timedOut.load());
    KEEL_CHECK(!set.referenced());
}

KEEL_TEST(executor_a_new_job_waits_for_a_late_participant_by_the_clock) {
    // begin() waits for the previous job's participants until a time it is given. It waited 200 000
    // spins, whose length is the processor's business: here a participant that leaves after 0.3 s is
    // waited for (no count of spins lasts that long), and one that does not leave is given up on at
    // the time and not before.
    struct Held {
        std::atomic<bool> inside{false};
        std::atomic<bool> release{false};
        std::atomic<bool> timedOut{false};
        static void run(void* context, std::uint32_t, std::uint32_t, Realtime&) noexcept {
            auto* self = static_cast<Held*>(context);
            self->inside.store(true, std::memory_order_release);
            if (!rt::testing::waitFor(self->release, 60'000'000'000)) {
                self->timedOut.store(true, std::memory_order_release);
            }
        }
    } held;
    const base::NonRealtime nrt;
    TaskSet set;
    KEEL_REQUIRE(set.configure(nrt, 1, {}).ok());
    const auto participate = [&](std::uint64_t job) {
        return std::thread([&set, job]() {
            const base::NonRealtime own;
            RealtimeThreadContext context(own, RealtimeThreadContext::Config{});
            RealtimeScope scope(context);
            static_cast<void>(set.run(1, scope.token(), 0, job));
        });
    };
    // Given up on at the time: the participant is inside its task and stays there.
    KEEL_REQUIRE(set.begin(TaskFunction{&Held::run, &held}));
    std::thread first = participate(set.job());
    KEEL_CHECK(waitUntil(nrt, [&]() { return held.inside.load(); }));
    const std::uint64_t jobBefore = set.job();
    const std::uint64_t refusedStart = base::monotonicNanos();
    const bool refused = !set.begin(TaskFunction{}, refusedStart + 100'000'000);
    const std::uint64_t refusedAfter = base::monotonicNanos() - refusedStart;
    KEEL_CHECK(refused);
    KEEL_CHECK(refusedAfter >= 100'000'000);
    KEEL_CHECK_EQ(set.job(), jobBefore); // nothing changed
    // Given no time, it gives up after its default.
    const std::uint64_t defaultStart = base::monotonicNanos();
    const bool refusedByDefault = !set.begin(TaskFunction{});
    const std::uint64_t defaultAfter = base::monotonicNanos() - defaultStart;
    KEEL_CHECK(refusedByDefault);
    KEEL_CHECK(defaultAfter >= TaskSet::kDefaultEnterWaitNanos);
    KEEL_CHECK_EQ(set.job(), jobBefore);
    held.release.store(true, std::memory_order_release);
    first.join();
    // Waited for: the participant leaves 0.3 s after begin() is called.
    held.inside.store(false, std::memory_order_release);
    held.release.store(false, std::memory_order_release);
    KEEL_REQUIRE(set.begin(TaskFunction{&Held::run, &held}));
    std::thread second = participate(set.job());
    KEEL_CHECK(waitUntil(nrt, [&]() { return held.inside.load(); }));
    std::thread releaser([&held]() {
        const base::NonRealtime own;
        base::sleepMillis(own, 300);
        held.release.store(true, std::memory_order_release);
    });
    const std::uint64_t waitedStart = base::monotonicNanos();
    const bool began = set.begin(TaskFunction{}, waitedStart + 30'000'000'000);
    const std::uint64_t waited = base::monotonicNanos() - waitedStart;
    releaser.join();
    second.join();
    KEEL_CHECK(began);
    std::printf("  begin(): gave up on a participant that stayed after %.3f s of 0.100 s, and after %.4f s given no time;\n"
                "  waited %.3f s for one that left\n",
                static_cast<double>(refusedAfter) * 1e-9, static_cast<double>(defaultAfter) * 1e-9, static_cast<double>(waited) * 1e-9);
    KEEL_CHECK(!held.timedOut.load());
    KEEL_CHECK(!set.busy());
}

KEEL_TEST(executor_dispatch_and_run_are_realtime_safe) {
    const base::NonRealtime nrt;
    RealtimeThreadContext context(nrt, RealtimeThreadContext::Config{});
    std::vector<TaskEdge> edges;
    for (std::uint32_t i = 0; i < 4; ++i) {
        edges.push_back({i, 4 + i});
    }
    TaskSet set;
    KEEL_REQUIRE(set.configure(nrt, 8, edges).ok());
    Recorder recorder;
    WorkerPool pool(nrt);
    WorkerPool::Config config;
    config.workers = 2;
    config.priority = base::ThreadPriority::High;
    config.requireRealtime = false;
    KEEL_REQUIRE(pool.start(nrt, config).ok());
    Executor executor;
    static_cast<void>(runBlock(executor, context, set, &pool, recorder.function(), 20'000'000));
    KEEL_CHECK_REALTIME_SAFE("executor block with an own pool", [&]() noexcept {
        recorder.reset();
        static_cast<void>(runBlock(executor, context, set, &pool, recorder.function(), 20'000'000));
    });
    KEEL_CHECK_EQ(recorder.runs[7].load(), 1u);
    pool.stop(nrt);
}

KEEL_TEST(executor_stress_thousands_of_tiny_blocks_with_realtime_workers) {
    // The benchmark's configuration: realtime-scheduled workers, empty tasks, blocks back to back.
    // A watchdog turns a hang into a failure with the set's counters printed.
    const base::NonRealtime nrt;
    RealtimeThreadContext context(nrt, RealtimeThreadContext::Config{});
    TaskSet set;
    KEEL_REQUIRE(set.configure(nrt, 8, {}).ok());
    struct Empty {
        static void run(void*, std::uint32_t, std::uint32_t, Realtime&) noexcept {}
    };
    const TaskFunction fn{&Empty::run, nullptr};
    WorkerPool pool(nrt);
    WorkerPool::Config config;
    config.workers = 4;
    config.requireRealtime = false;
    KEEL_REQUIRE(pool.start(nrt, config).ok());
    Executor executor;
    std::atomic<std::uint64_t> progress{0};
    std::atomic<bool> stop{false};
    std::thread watchdog([&]() {
        std::uint64_t last = 0;
        int stale = 0;
        while (!stop.load()) {
            base::sleepMillis(nrt, 100);
            const std::uint64_t now = progress.load();
            stale = now == last ? stale + 1 : 0;
            last = now;
            if (stale >= 100) { // 10 s without a block (or inside the stop)
                std::fprintf(stderr,
                             "executor stress: hang after %llu blocks: participants %u abandoned %d level0 claimed %u done %u of %u; "
                             "stats parallel %llu serial %llu skipped %llu abandoned %llu\n",
                             static_cast<unsigned long long>(now), set.participants(), set.abandoned() ? 1 : 0, set.claimed(0),
                             set.completed(0), set.levelSize(0), static_cast<unsigned long long>(executor.stats().parallelBlocks),
                             static_cast<unsigned long long>(executor.stats().serialBlocks),
                             static_cast<unsigned long long>(executor.stats().skippedBlocks),
                             static_cast<unsigned long long>(executor.stats().abandonedBlocks));
                std::fflush(stderr);
                std::abort();
            }
        }
    });
    for (std::uint64_t block = 0; block < 100000; ++block) {
        static_cast<void>(runBlock(executor, context, set, &pool, fn, 5'000'000));
        progress.store(block + 1);
    }
    progress.store(200000); // the stop is watched too (a worker that never leaves hangs the join)
    pool.stop(nrt);
    stop.store(true);
    watchdog.join();
    KEEL_CHECK(executor.stats().blocks == 100000);
    KEEL_CHECK(executor.stats().skippedBlocks < 100000);
}
