#pragma once

#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/base/thread.hpp>
#include <keel/rt/scope.hpp>
#include <keel/rt/task_set.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

// An own pool of realtime worker threads (docs/MULTICORE.md §2, ADR-0009). Workers park in the
// kernel on the pool's epoch, wake once per block through rt::wakeWorkers, run the dispatched
// TaskSet inside their own RealtimeScope until it completes, spin briefly for the next block and
// park again. Activation rule: the pool reports realtimeReady() only when every worker obtained
// realtime scheduling; the Executor runs serially otherwise (RS-5).
//
// One set at a time: dispatch() counts the workers into the set (TaskSet::hold) and refuses
// another set until every worker has returned from the previous one, so a worker the scheduler
// parked between taking the set's address and entering it keeps the set alive (its owner sees
// referenced()), sees no later dispatch and matches its hold with its release.
//
// Threads: start/stop on Control; dispatch on the audio thread.

namespace keel::rt {

class WorkerPool final : public WorkerSource {
public:
    struct Config {
        std::uint32_t workers = 1;                                   ///< 1..kMaxWorkers
        base::ThreadPriority priority = base::ThreadPriority::Realtime;
        bool requireRealtime = true;                                 ///< ready only with realtime scheduling
        std::uint32_t spinBeforeParkMicros = 200;                    ///< spin for the next block before parking
        RealtimeThreadContext::Config context{};
        /// A scheduling probe for tests: a worker calls it with the set it was handed, after
        /// taking the set's address and before entering run(); false skips the run (the worker
        /// still releases the set as usual). Null in products.
        bool (*beforeRun)(void* context, TaskSet& set, std::uint32_t worker) noexcept = nullptr;
        void* beforeRunContext = nullptr;
        /// Longest a worker waits at a level barrier for a task another participant claimed. A
        /// thread the OS starved must not keep the workers, or a stop, waiting without bound: past
        /// this the worker marks the job abandoned and leaves, and the set recovers once the
        /// claimer finishes. 0 means the default; the most is kMaxBarrierNanos. A test whose
        /// subject is results rather than timing raises it with the audio thread's budget, so that
        /// no scheduler delay can abandon one of its blocks (docs/TESTING.md). After the fields that
        /// existed before it, so that a positional initialiser written before it keeps its meaning.
        std::uint64_t barrierNanos = 500'000'000;
        /// A second scheduling probe for tests: a worker calls it once, when it has said it has
        /// started and before it looks at anything else. It stands in for a thread the system is slow
        /// to run for the first time: whatever the pool is asked meanwhile - a dispatch, a stop -
        /// happens before the worker's first look. Null in products. Last, for the reason above.
        void (*afterStart)(void* context, std::uint32_t worker) noexcept = nullptr;
        void* afterStartContext = nullptr;
    };
    static constexpr std::uint32_t kMaxWorkers = 63;
    /// An hour: a worker's deadline is a sum on the monotonic clock, and no wait is unbounded (RS-5).
    static constexpr std::uint64_t kMaxBarrierNanos = 3'600'000'000'000;

    explicit WorkerPool(const base::NonRealtime& nrt) noexcept;
    ~WorkerPool() override;
    WorkerPool(const WorkerPool&) = delete;
    WorkerPool& operator=(const WorkerPool&) = delete;

    // ---- Control ---------------------------------------------------------------------------------
    /// Starts the workers. Fails when a thread cannot be created; a worker without realtime
    /// scheduling starts but leaves the pool not ready (see readyStatus()).
    [[nodiscard]] base::Status start(const base::NonRealtime& nrt, const Config& config);
    /// Stops and joins every worker (waits for a running job to finish). A worker serves what was
    /// dispatched before it leaves, so a set dispatched before the stop is given back however late
    /// its workers wake (until 2026-11-12 it could stay held for good). The audio thread must be out
    /// of dispatch() and stay out - stop the stream first, as the standalone host does: a dispatch
    /// that overlaps the stop may find some workers gone, and their holds are then never released.
    void stop(const base::NonRealtime& nrt) noexcept;
    [[nodiscard]] bool running() const noexcept { return !workers_.empty(); }
    /// Why the pool is not ready (success when it is).
    [[nodiscard]] base::Status readyStatus() const noexcept { return readyStatus_; }
    [[nodiscard]] std::uint64_t wakes() const noexcept { return wakes_.load(std::memory_order_relaxed); }
    /// The barrier the workers wait with: Config::barrierNanos after its default and its ceiling.
    [[nodiscard]] std::uint64_t barrierNanos() const noexcept { return config_.barrierNanos; }
    [[nodiscard]] std::uint64_t jobsRun(std::uint32_t worker) const noexcept;
    /// Workers that have not returned from the last dispatched set (0: the pool may take another;
    /// a worker reports back just before its release of the set).
    [[nodiscard]] std::uint32_t outstanding() const noexcept { return outstanding_.load(std::memory_order_acquire); }

    // ---- WorkerSource (audio thread) ---------------------------------------------------------------
    [[nodiscard]] std::uint32_t workerCount() const noexcept override { return static_cast<std::uint32_t>(workers_.size()); }
    [[nodiscard]] bool realtimeReady() const noexcept override { return ready_.load(std::memory_order_acquire); }
    bool dispatch(TaskSet& set, Realtime& rt) noexcept override;

private:
    struct Worker {
        WorkerPool* pool = nullptr;
        std::uint32_t index = 0; ///< participant index (1-based)
        base::Thread thread;
        std::unique_ptr<RealtimeThreadContext> context;
        std::atomic<std::uint64_t> jobs{0};
        std::atomic<bool> started{false};
        /// The dispatch count as start() read it before the thread was made: the worker counts from
        /// here and not from what it finds when it first runs, which may be long after it was made, so
        /// a dispatch in between is still one it has not served.
        std::uint64_t served = 0;
    };

    static void entry(void* context) noexcept;
    void workerLoop(Worker& worker) noexcept;
    /// Takes the dispatched set, enters it (unless the test probe says no) and gives it back: one
    /// hold, one release, whatever else happens.
    void serve(Worker& worker) noexcept;

    Config config_{};
    std::vector<std::unique_ptr<Worker>> workers_;
    std::atomic<std::uint64_t> epoch_{0};
    std::atomic<TaskSet*> set_{nullptr};
    std::atomic<std::uint64_t> job_{0}; ///< the set's job number the workers were dispatched for
    /// Counts dispatches. Each worker keeps the count it has served, so a dispatch is mail it finds
    /// whenever it next looks - after a wake, before it waits, before it stops - and not an edge of
    /// the epoch that it had to be awake to see.
    std::atomic<std::uint64_t> dispatches_{0};
    /// Workers that have not returned from the last dispatched set; on its own line, away from
    /// the epoch the workers spin on, so a return does not bounce that line.
    alignas(KEEL_CACHE_LINE_SIZE) std::atomic<std::uint32_t> outstanding_{0};
    std::atomic<bool> stopping_{false};
    std::atomic<bool> ready_{false};
    std::atomic<std::uint64_t> wakes_{0};
    base::Status readyStatus_{};
};

} // namespace keel::rt
