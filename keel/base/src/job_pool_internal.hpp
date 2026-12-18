#pragma once

#include <keel/base/condition_variable.hpp>
#include <keel/base/job_group.hpp>
#include <keel/base/job_pool.hpp>
#include <keel/base/mutex.hpp>
#include <keel/base/thread.hpp>

#include <atomic>
#include <cstdint>
#include <source_location>

// The job pool's internals, shared by job_pool.cpp (the threads, their lifetime and the queue) and
// job_group.cpp (the owner's side). Everything here is guarded by JobPoolState::mutex unless its
// comment says otherwise. docs/adr/0050-background-jobs.md has the rules and, in its "Implemented"
// note, how this meets them.

namespace keel::base::detail {

inline constexpr uint32_t kJobPriorities = 2; // indexed by static_cast<uint32_t>(JobPriority)

struct JobGroupState;

/// One submitted job, pending or running. Allocated by submit; freed by the worker that ran it, or
/// by the thread whose cancel or close dropped it, outside the lock (its captures run user code).
struct JobRecord {
    MoveOnlyJob job;
    JobGroupState* group = nullptr;
    JobRecord* next = nullptr; ///< pending: next in its group's queue; running: next in its running list
    JobRecord* prev = nullptr; ///< running list only
    uint64_t batch = 0;        ///< 0: no batch
    uint32_t slot = 0;
    JobPriority priority = JobPriority::Normal;
    /// Set when a cancel or the group's close reaches the job while it runs. Writer: the thread that
    /// cancels, under the pool's mutex. Reader: the job, through JobContext::cancelled(), without the
    /// lock. Release and acquire so that a job seeing the flag also sees what the canceller did before
    /// it; nothing is published with it, so the order only matters to the job's own logic.
    std::atomic<bool> cancelled{false};
};

/// Pending records in submission order, linked through JobRecord::next.
struct JobQueue {
    JobRecord* head = nullptr;
    JobRecord* tail = nullptr;

    void push(JobRecord& record) noexcept;
    [[nodiscard]] JobRecord* pop() noexcept;
    [[nodiscard]] bool empty() const noexcept { return head == nullptr; }
};

/// One group. Owned jointly by its JobGroup handle, until its close has finished waiting, and by
/// its running jobs: `refs` counts them, and whoever drops it to zero frees the state.
struct JobGroupState {
    uint64_t serial = 0; ///< unique in the process and never reused; batches name their group by it
    uint32_t maxConcurrent = 1;
    Milliseconds closeDeadline{};
    uint32_t refs = 1;
    uint32_t running = 0;
    uint32_t pending = 0;
    uint64_t slotsInUse = 0; ///< bit i: slot i is held by a running job
    uint64_t lastBatch = 0;  ///< the last batch id handed out
    bool closed = false;     ///< closed or abandoned: no submit is accepted
    JobQueue queue[kJobPriorities];
    JobRecord* runningHead = nullptr;
    // Membership of the pool's rings of groups with pending jobs, one ring per priority.
    JobGroupState* ringNext[kJobPriorities] = {};
    JobGroupState* ringPrev[kJobPriorities] = {};
    bool inRing[kJobPriorities] = {};
};

/// The groups with pending jobs of one priority, in the order the pool takes them (rule 4).
struct GroupRing {
    JobGroupState* head = nullptr;

    void append(JobGroupState& group, uint32_t priority) noexcept;
    void remove(JobGroupState& group, uint32_t priority) noexcept;
};

enum class PoolPhase : uint8_t {
    Stopped,  ///< no thread
    Running,  ///< threads started, at least one group open
    Stopping, ///< the last group's close is joining the threads
    Retiring, ///< the last group went away on a pool thread: the threads leave once idle, unjoined
    Reaping,  ///< an open is joining retired threads before it starts new ones
};

struct WorkerSlot {
    Thread thread;
    uint32_t index = 0;
};

/// The condition variables, the worker slots and the queue. Allocated by the first open and kept
/// while the binary is loaded, so a waiter can never outlive what it waits on.
struct PoolRuntime {
    ConditionVariable work;     ///< workers sleep here until a job can start or the phase changes
    ConditionVariable progress; ///< owners sleep here until a job finishes or the phase changes
    GroupRing rings[kJobPriorities];
    WorkerSlot workers[JobPool::kMaxThreads];
    /// Threads of the current start; written only while no other thread can start or join them.
    uint32_t threadCount = 0;
    uint32_t pendingJobs = 0;
    uint32_t runningJobs = 0;
};

/// The process-wide state (rule 2).
struct JobPoolState {
    Mutex mutex;
    PoolRuntime* runtime = nullptr;
    PoolPhase phase = PoolPhase::Stopped;
    JobPoolOptions options{};
    uint32_t openGroups = 0;
    uint32_t groupStates = 0; ///< open groups plus closed ones whose jobs still run
    uint64_t lastSerial = 0;
    uint64_t starts = 0;
    uint64_t threadsStarted = 0;
    uint64_t jobsRun = 0;
    uint64_t closeTimeouts = 0;
    /// The ids of the live pool threads, so that a call can tell whether it runs on one. Writer: each
    /// worker, for its own entry, when it starts and when it leaves. Reader: any thread, without the
    /// lock, only ever asking about itself; its own id was stored before any job ran on it (program
    /// order), so acquire and release are more than it needs and cost nothing here.
    std::atomic<ThreadId> threadIds[JobPool::kMaxThreads];
    /// Workers inside their loop. Writer: each worker, entering and leaving. Reader: snapshot().
    std::atomic<uint32_t> liveThreads{0};
};

/// The one JobPoolState of this binary.
[[nodiscard]] JobPoolState& jobPoolState() noexcept;

/// The thread count a start with these options gets: min(2, hardware threads) by default.
[[nodiscard]] uint32_t resolveThreadCount(const JobPoolOptions& options) noexcept;

/// True on one of this binary's pool threads.
[[nodiscard]] bool onPoolThread() noexcept;

/// A misuse the rules name: reported through the assert handler in checked builds, silent otherwise.
void reportJobMisuse(const char* what, std::source_location where = std::source_location::current()) noexcept;

/// Opens a group, starting or restarting the pool as its phase requires (not on a pool thread).
[[nodiscard]] Result<JobGroupState*> openGroup(const NonRealtime& nrt,
                                               const JobGroupOptions& options) noexcept;
/// Queues a record of an open group. Lock held.
void enqueueLocked(JobPoolState& pool, JobRecord& record) noexcept;
/// Unlinks the group's pending jobs - all of them, or those of `batch` - and flags its matching
/// running ones. Returns the unlinked records for the caller to destroy after unlocking. Lock held.
[[nodiscard]] JobRecord* withdrawLocked(JobPoolState& pool, JobGroupState& group, bool all,
                                        uint64_t batch) noexcept;
/// Destroys records and their jobs' captures. Never with the lock held.
void destroyRecords(JobRecord* records) noexcept;
/// Waits up to `deadline` for the group to have nothing pending or running.
[[nodiscard]] bool waitGroupIdle(JobGroupState& group, Milliseconds deadline) noexcept;
/// Rule 6's close, from a thread that is not a pool thread. Consumes the handle's reference.
[[nodiscard]] Status closeGroup(const NonRealtime& nrt, JobGroupState& group, Milliseconds deadline) noexcept;
/// The destructor's close on a pool thread: withdraws everything, waits for nothing, and when this
/// was the last group lets the threads retire. Consumes the handle's reference.
void abandonGroup(JobGroupState& group) noexcept;

} // namespace keel::base::detail
