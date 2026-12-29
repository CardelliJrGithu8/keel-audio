#include <keel/base/job_pool.hpp>

#include "job_pool_internal.hpp"

#include <keel/base/assert.hpp>
#include <keel/base/clock.hpp>
#include <keel/base/rt_registry.hpp>

#include <bit>
#include <cstdio>
#include <new>

#if KEEL_ARCH_X64
#if KEEL_COMPILER_MSVC
#include <intrin.h>
#else
#include <xmmintrin.h>
#endif
#elif KEEL_ARCH_ARM64 && KEEL_COMPILER_MSVC
#include <intrin.h>
#endif

// The shared pool of Worker threads (docs/adr/0050-background-jobs.md). This file holds the threads,
// their lifetime and the queue; job_group.cpp holds the owner's side. One mutex guards everything,
// and it is held only for bookkeeping: never while a job, a job's destructor or a join runs.

namespace keel::base::detail {

namespace {

/// Holds the pool's state and never destroys it. Its destructor runs when the binary unloads -
/// under the loader lock for a DLL, possibly on a worker that outlived the last group and now runs
/// the unload itself (docs/reviews/2026-09-24-unload) - or when an executable returns from main
/// while a group it leaked still has threads. So it never stops, wakes or joins a thread and never
/// destroys the mutex a live thread may hold: with no thread alive it frees the runtime, and
/// otherwise it leaves everything to the process.
union ImmortalPool {
    JobPoolState state;

    constexpr ImmortalPool() noexcept : state() {}
    ImmortalPool(const ImmortalPool&) = delete;
    ImmortalPool& operator=(const ImmortalPool&) = delete;
    ~ImmortalPool() {
        if (state.phase == PoolPhase::Stopped) {
            delete state.runtime;
            state.runtime = nullptr;
        }
    }
};

constinit ImmortalPool gPool;

// ---- The floating-point control state (rule 10) -------------------------------------------------

#if KEEL_ARCH_X64
// MXCSR bits 6..15 are control: denormals-are-zero, the six exception masks, rounding and
// flush-to-zero. Bits 0..5 are sticky exception flags that ordinary arithmetic sets (an inexact
// result sets one), so they are restored with the rest but never compared.
constexpr uint64_t kFpControlBits = 0xFFC0;
uint64_t readFpControl() noexcept { return _mm_getcsr(); }
void writeFpControl(uint64_t value) noexcept { _mm_setcsr(static_cast<unsigned int>(value)); }
#else
// FPCR holds control bits only; the flags live in FPSR. NOT VERIFIED: no ARM64 machine has run it.
constexpr uint64_t kFpControlBits = ~uint64_t{0};
#if KEEL_COMPILER_MSVC
uint64_t readFpControl() noexcept { return static_cast<uint64_t>(_ReadStatusReg(ARM64_FPCR)); }
void writeFpControl(uint64_t value) noexcept { _WriteStatusReg(ARM64_FPCR, static_cast<__int64>(value)); }
#else
uint64_t readFpControl() noexcept {
    uint64_t value = 0;
    __asm__ volatile("mrs %0, fpcr" : "=r"(value));
    return value;
}
void writeFpControl(uint64_t value) noexcept { __asm__ volatile("msr fpcr, %0" : : "r"(value)); }
#endif
#endif

// ---- The queue ----------------------------------------------------------------------------------

/// The next job to start, taken off its queue: Normal before Background, and within a priority the
/// first group of the ring that is below its concurrency, which then goes to the back of the ring.
/// A group at its limit keeps its place, so it is first in line once a job of it finishes.
JobRecord* pickLocked(PoolRuntime& runtime) noexcept {
    for (uint32_t priority = kJobPriorities; priority-- > 0;) { // Normal is 1, Background 0
        GroupRing& ring = runtime.rings[priority];
        JobGroupState* const first = ring.head;
        if (first == nullptr) {
            continue;
        }
        JobGroupState* group = first;
        do {
            if (group->running < group->maxConcurrent) {
                JobRecord* record = group->queue[priority].pop();
                --group->pending;
                --runtime.pendingJobs;
                ring.remove(*group, priority);
                if (!group->queue[priority].empty()) {
                    ring.append(*group, priority); // its turn is over: to the back
                }
                return record;
            }
            group = group->ringNext[priority];
        } while (group != first);
    }
    return nullptr;
}

void startJobLocked(PoolRuntime& runtime, JobRecord& record) noexcept {
    JobGroupState& group = *record.group;
    // running < maxConcurrent <= 64 here, so one of the first maxConcurrent slots is free.
    record.slot = static_cast<uint32_t>(std::countr_one(group.slotsInUse));
    group.slotsInUse |= uint64_t{1} << record.slot;
    ++group.running;
    ++group.refs;
    record.prev = nullptr;
    record.next = group.runningHead;
    if (group.runningHead != nullptr) {
        group.runningHead->prev = &record;
    }
    group.runningHead = &record;
    ++runtime.runningJobs;
}

void releaseGroupLocked(JobPoolState& pool, JobGroupState& group) noexcept {
    if (--group.refs == 0) {
        // Only a closed group loses its handle's reference, and a close empties its queues.
        delete &group;
        --pool.groupStates;
    }
}

/// Retires a job whose captures are already gone (runJob), and frees its record.
void finishJobLocked(JobPoolState& pool, JobRecord& record) noexcept {
    PoolRuntime& runtime = *pool.runtime;
    JobGroupState& group = *record.group;
    if (record.prev != nullptr) {
        record.prev->next = record.next;
    } else {
        group.runningHead = record.next;
    }
    if (record.next != nullptr) {
        record.next->prev = record.prev;
    }
    group.slotsInUse &= ~(uint64_t{1} << record.slot);
    --group.running;
    --runtime.runningJobs;
    ++pool.jobsRun;
    const bool quiet = group.running == 0;
    const bool mayStartAnother = group.pending > 0;
    releaseGroupLocked(pool, group); // the group may be gone after this
    delete &record;
    if (quiet) {
        runtime.progress.notifyAll(); // waitIdle and closeWith re-test their groups
    }
    if (mayStartAnother) {
        runtime.work.notifyOne(); // a job its group's limit held back can start now
    }
}

/// Runs one job outside the lock, destroys its captures, and puts the thread back as it was.
void runJob(JobRecord& record, uint64_t savedFp) noexcept {
    {
        JobContext context(record.cancelled, record.slot);
        record.job(context);
    }
    // First, before anything else runs here: a realtime scope left open would make the RT guard
    // treat the captures' destructors, the pool's own lock and every later job as realtime code.
    const int32_t realtimeSlot = rtreg::currentThreadSlot();
    if (realtimeSlot >= 0) {
        rtreg::unregisterSlot(realtimeSlot);
        reportJobMisuse("a job returned with its thread still registered as realtime (ADR-0050 rule 1)");
    }
    record.job.reset(); // the captures go now, on this thread, before the job counts as finished
    if (((readFpControl() ^ savedFp) & kFpControlBits) != 0) {
        reportJobMisuse("a job changed the floating-point control state and left it changed "
                        "(ADR-0050 rule 10)"); // silent in release builds, like every report here
    }
    writeFpControl(savedFp);
}

void workerEntry(void* context) noexcept {
    WorkerSlot& slot = *static_cast<WorkerSlot*>(context);
    JobPoolState& pool = gPool.state;
    pool.threadIds[slot.index].store(currentThreadId(), std::memory_order_release);
    pool.liveThreads.fetch_add(1, std::memory_order_acq_rel);
    const uint64_t savedFp = readFpControl();
    JobRecord* finished = nullptr;
    for (;;) {
        JobRecord* next = nullptr;
        {
            LockGuard lock(pool.mutex);
            if (finished != nullptr) {
                finishJobLocked(pool, *finished);
                finished = nullptr;
            }
            PoolRuntime& runtime = *pool.runtime;
            for (;;) {
                next = pickLocked(runtime);
                if (next != nullptr || pool.phase != PoolPhase::Running) {
                    break;
                }
                runtime.work.wait(lock);
            }
            if (next == nullptr) {
                // Stopping, Retiring or Reaping, with nothing left that could start: leave.
                pool.threadIds[slot.index].store(0, std::memory_order_release);
                pool.liveThreads.fetch_sub(1, std::memory_order_acq_rel);
                return;
            }
            startJobLocked(runtime, *next);
        }
        runJob(*next, savedFp);
        finished = next;
    }
}

} // namespace

// ---- Shared with job_group.cpp --------------------------------------------------------------------

JobPoolState& jobPoolState() noexcept { return gPool.state; }

uint32_t resolveThreadCount(const JobPoolOptions& options) noexcept {
    const uint32_t hardware = hardwareThreadCount();
    const uint32_t cap = hardware < JobPool::kMaxThreads ? hardware : JobPool::kMaxThreads;
    const uint32_t wanted = options.threads == 0 ? 2u : options.threads;
    return wanted < cap ? wanted : cap;
}

bool onPoolThread() noexcept {
    const ThreadId self = currentThreadId();
    for (const std::atomic<ThreadId>& id : gPool.state.threadIds) {
        if (id.load(std::memory_order_acquire) == self) {
            return true;
        }
    }
    return false;
}

void reportJobMisuse(const char* what, std::source_location where) noexcept {
#if KEEL_CHECKS_ENABLED
    assertFailed("precondition", what, where.file_name(), static_cast<int>(where.line()));
#else
    static_cast<void>(what);
    static_cast<void>(where);
#endif
}

void JobQueue::push(JobRecord& record) noexcept {
    record.next = nullptr;
    if (tail == nullptr) {
        head = &record;
    } else {
        tail->next = &record;
    }
    tail = &record;
}

JobRecord* JobQueue::pop() noexcept {
    JobRecord* record = head;
    if (record != nullptr) {
        head = record->next;
        if (head == nullptr) {
            tail = nullptr;
        }
        record->next = nullptr;
    }
    return record;
}

void GroupRing::append(JobGroupState& group, uint32_t priority) noexcept {
    if (head == nullptr) {
        group.ringNext[priority] = &group;
        group.ringPrev[priority] = &group;
        head = &group;
    } else {
        JobGroupState* tail = head->ringPrev[priority];
        group.ringNext[priority] = head;
        group.ringPrev[priority] = tail;
        tail->ringNext[priority] = &group;
        head->ringPrev[priority] = &group;
    }
    group.inRing[priority] = true;
}

void GroupRing::remove(JobGroupState& group, uint32_t priority) noexcept {
    if (!group.inRing[priority]) {
        return;
    }
    JobGroupState* next = group.ringNext[priority];
    if (next == &group) {
        head = nullptr;
    } else {
        JobGroupState* prev = group.ringPrev[priority];
        prev->ringNext[priority] = next;
        next->ringPrev[priority] = prev;
        if (head == &group) {
            head = next;
        }
    }
    group.ringNext[priority] = nullptr;
    group.ringPrev[priority] = nullptr;
    group.inRing[priority] = false;
}

void enqueueLocked(JobPoolState& pool, JobRecord& record) noexcept {
    PoolRuntime& runtime = *pool.runtime;
    JobGroupState& group = *record.group;
    const auto priority = static_cast<uint32_t>(record.priority);
    group.queue[priority].push(record);
    ++group.pending;
    ++runtime.pendingJobs;
    if (!group.inRing[priority]) {
        runtime.rings[priority].append(group, priority); // a group with new work joins at the back
    }
    if (group.running < group.maxConcurrent) {
        runtime.work.notifyOne();
    }
}

JobRecord* withdrawLocked(JobPoolState& pool, JobGroupState& group, bool all, uint64_t batch) noexcept {
    PoolRuntime& runtime = *pool.runtime;
    JobQueue dropped;
    for (uint32_t priority = 0; priority < kJobPriorities; ++priority) {
        JobQueue kept;
        while (JobRecord* record = group.queue[priority].pop()) {
            if (all || record->batch == batch) {
                dropped.push(*record);
                --group.pending;
                --runtime.pendingJobs;
            } else {
                kept.push(*record);
            }
        }
        group.queue[priority] = kept;
        if (kept.empty()) {
            runtime.rings[priority].remove(group, priority);
        }
    }
    // A running job is never interrupted; it sees the flag through JobContext::cancelled(). Jobs
    // submitted after this call get records of their own, so the cancel does not reach them.
    for (JobRecord* record = group.runningHead; record != nullptr; record = record->next) {
        if (all || record->batch == batch) {
            record->cancelled.store(true, std::memory_order_release);
        }
    }
    if (group.pending == 0 && group.running == 0) {
        runtime.progress.notifyAll(); // a waitIdle may be waiting for exactly this
    }
    return dropped.head;
}

void destroyRecords(JobRecord* records) noexcept {
    while (records != nullptr) {
        JobRecord* next = records->next;
        delete records; // runs the job's captures' destructors, on the calling thread
        records = next;
    }
}

namespace {

/// Starts the threads (lock held; they wait on it before they look at anything). A thread that
/// cannot be created after the first leaves the pool smaller; without the first, open fails.
Status startLocked(const NonRealtime& nrt, JobPoolState& pool) noexcept {
    PoolRuntime& runtime = *pool.runtime;
    const uint32_t count = resolveThreadCount(pool.options);
    const ThreadPriority priority =
        pool.options.belowNormal ? ThreadPriority::BelowNormal : ThreadPriority::Normal;
    runtime.threadCount = 0;
    pool.phase = PoolPhase::Running;
    for (uint32_t i = 0; i < count; ++i) {
        WorkerSlot& slot = runtime.workers[i];
        slot.index = i;
        char name[32];
        static_cast<void>(std::snprintf(name, sizeof(name), "keel-jobs-%u", i + 1));
        const Status started = slot.thread.start(nrt, name, &workerEntry, &slot, priority);
        if (!started.ok()) {
            if (i == 0) {
                pool.phase = PoolPhase::Stopped;
                return started;
            }
            break;
        }
        runtime.threadCount = i + 1;
        ++pool.threadsStarted;
    }
    ++pool.starts;
    return Status::success();
}

/// Joins every thread of the current start, without the lock. The phase (Stopping or Reaping) keeps
/// every other open and close away from the slots meanwhile, and a worker leaves only when nothing
/// it could run is left, so each join also waits for that worker's last job and its captures.
void joinWorkers(const NonRealtime& nrt, JobPoolState& pool) noexcept {
    PoolRuntime& runtime = *pool.runtime;
    for (uint32_t i = 0; i < runtime.threadCount; ++i) {
        if (runtime.workers[i].thread.joinable()) {
            runtime.workers[i].thread.join(nrt);
        }
    }
}

} // namespace

Result<JobGroupState*> openGroup(const NonRealtime& nrt, const JobGroupOptions& options) noexcept {
    JobPoolState& pool = gPool.state;
    auto* group = new (std::nothrow) JobGroupState{};
    if (group == nullptr) {
        return baseError(BaseError::OutOfMemory, "JobGroup::open: no memory for the group");
    }
    for (;;) {
        {
            LockGuard lock(pool.mutex);
            if (pool.runtime == nullptr) {
                pool.runtime = new (std::nothrow) PoolRuntime{};
                if (pool.runtime == nullptr) {
                    delete group;
                    return baseError(BaseError::OutOfMemory, "JobGroup::open: no memory for the pool");
                }
            }
            PoolRuntime& runtime = *pool.runtime;
            // A last close or a reap owns the threads until it sets the phase back to Stopped.
            runtime.progress.wait(lock, [] {
                const PoolPhase phase = gPool.state.phase;
                return phase != PoolPhase::Stopping && phase != PoolPhase::Reaping;
            });
            if (pool.phase != PoolPhase::Retiring) {
                if (pool.phase == PoolPhase::Stopped) {
                    const Status started = startLocked(nrt, pool);
                    if (!started.ok()) {
                        delete group;
                        return started.error();
                    }
                }
                const uint32_t threads = runtime.threadCount;
                group->serial = ++pool.lastSerial;
                const uint32_t wanted = options.maxConcurrent == 0 ? 1u : options.maxConcurrent;
                group->maxConcurrent = wanted < threads ? wanted : threads;
                group->closeDeadline = options.closeDeadline;
                ++pool.openGroups;
                ++pool.groupStates;
                return group;
            }
            // The last group went away on a pool thread and its threads are leaving on their own.
            // They cannot be joined from there; they are joined here, before new ones start.
            pool.phase = PoolPhase::Reaping;
        }
        joinWorkers(nrt, pool);
        LockGuard lock(pool.mutex);
        pool.phase = PoolPhase::Stopped;
        pool.runtime->progress.notifyAll();
    }
}

bool waitGroupIdle(JobGroupState& group, Milliseconds deadline) noexcept {
    JobPoolState& pool = gPool.state;
    LockGuard lock(pool.mutex);
    return pool.runtime->progress.waitFor(lock, deadline,
                                          [&group] { return group.pending == 0 && group.running == 0; });
}

Status closeGroup(const NonRealtime& nrt, JobGroupState& group, Milliseconds deadline) noexcept {
    JobPoolState& pool = gPool.state;
    const uint64_t deadlineNanos = monotonicNanos() + deadline.nanos();
    JobRecord* dropped = nullptr;
    bool last = false;
    {
        LockGuard lock(pool.mutex);
        dropped = withdrawLocked(pool, group, true, 0);
        group.closed = true;
        --pool.openGroups;
        last = pool.openGroups == 0;
        if (last) {
            pool.phase = PoolPhase::Stopping;
            pool.runtime->work.notifyAll(); // idle workers leave now, busy ones after their job
        }
    }
    destroyRecords(dropped);
    bool overran = false;
    if (last) {
        // Rule 6, the last group: no thread may be left running this binary's code once its last
        // owner is gone, whatever the deadline. Each join waits for that worker's job, earlier
        // closes' overrunning jobs included.
        joinWorkers(nrt, pool);
        LockGuard lock(pool.mutex);
        releaseGroupLocked(pool, group);
        pool.phase = PoolPhase::Stopped;
        pool.runtime->progress.notifyAll(); // an open waiting for the threads to be joined
        overran = monotonicNanos() > deadlineNanos;
        pool.closeTimeouts += overran ? 1u : 0u;
    } else {
        // Rule 6, another group is open: wait for this group's running jobs up to the deadline. A
        // job that overruns keeps its own reference to the state and frees it when it finishes.
        LockGuard lock(pool.mutex);
        overran = !pool.runtime->progress.waitUntil(lock, deadlineNanos,
                                                    [&group] { return group.running == 0; });
        releaseGroupLocked(pool, group);
        pool.closeTimeouts += overran ? 1u : 0u;
    }
    if (overran) {
        return baseError(BaseError::Timeout, "JobGroup::closeWith: a job was still running at the deadline");
    }
    return Status::success();
}

void abandonGroup(JobGroupState& group) noexcept {
    JobPoolState& pool = gPool.state;
    JobRecord* dropped = nullptr;
    {
        LockGuard lock(pool.mutex);
        dropped = withdrawLocked(pool, group, true, 0);
        group.closed = true;
        --pool.openGroups;
        if (pool.openGroups == 0) {
            // A pool thread cannot join itself. The threads leave once idle and the next open joins
            // them; if the binary unloads first, the last of them to exit runs the unload itself.
            pool.phase = PoolPhase::Retiring;
            pool.runtime->work.notifyAll();
        }
        releaseGroupLocked(pool, group);
    }
    destroyRecords(dropped);
}

} // namespace keel::base::detail

namespace keel::base {

Status JobPool::configure(const NonRealtime& nrt, const JobPoolOptions& options) noexcept {
    static_cast<void>(nrt);
    detail::JobPoolState& pool = detail::jobPoolState();
    LockGuard lock(pool.mutex);
    if (pool.openGroups != 0) {
        return baseError(BaseError::Busy, "JobPool::configure: a job group is open");
    }
    pool.options = options;
    return Status::success();
}

JobPoolSnapshot JobPool::snapshot(const NonRealtime& nrt) noexcept {
    static_cast<void>(nrt);
    detail::JobPoolState& pool = detail::jobPoolState();
    LockGuard lock(pool.mutex);
    JobPoolSnapshot result;
    result.openGroups = pool.openGroups;
    result.drainingGroups = pool.groupStates - pool.openGroups;
    result.liveThreads = pool.liveThreads.load(std::memory_order_acquire);
    result.threads = pool.phase == detail::PoolPhase::Stopped || pool.runtime == nullptr
                         ? detail::resolveThreadCount(pool.options)
                         : pool.runtime->threadCount;
    if (pool.runtime != nullptr) {
        result.pendingJobs = pool.runtime->pendingJobs;
        result.runningJobs = pool.runtime->runningJobs;
    }
    result.starts = pool.starts;
    result.threadsStarted = pool.threadsStarted;
    result.jobsRun = pool.jobsRun;
    result.closeTimeouts = pool.closeTimeouts;
    return result;
}

} // namespace keel::base
