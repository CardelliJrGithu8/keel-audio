#pragma once

#include <keel/base/clock.hpp>
#include <keel/base/owned_function.hpp>
#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>

#include <atomic>
#include <cstdint>

// Background jobs on the process's shared pool of Worker threads (docs/adr/0050-background-jobs.md;
// the pool itself is in job_pool.hpp). Each owner - a plug-in instance, an editor, a tool's run -
// opens a JobGroup, submits jobs to it, cancels its own pending work, waits for it when it must,
// and closes it when it goes away. The threads sleep until a job is submitted; nothing polls.
//
// Order. Among the jobs that can start, the pool starts every Normal job before any Background job;
// within a priority it takes groups in turn, so a group that submits a thousand jobs does not starve
// one that submits one; within a group, jobs of one priority start in submission order. A group runs
// at most maxConcurrent jobs at once, and a group at its limit does not keep a thread from other
// groups' work, Background work included. Fairness acts only between job starts: keep one job to
// tens of milliseconds and split longer work into several. This is a queue, not a task graph.
//
// Jobs own what they touch. A job is a move-only `void(JobContext&) noexcept` callable that
// captures by value or by shared ownership, never a reference or pointer into its owner, because a
// job can outlive its group's close. Captures up to OwnedFunction's inline size cost no allocation;
// larger ones are allocated when the job is built, which is non-realtime by submit's signature. A
// job is never interrupted: it checks JobContext::cancelled() at intervals its author can bound
// (Keel's own jobs: at least every 10 ms of work) and returns soon after it turns true.
//
// Results reach the audio thread only through the rt primitives (Handoff, Mailbox), which is the
// owner's business: the pool knows nothing of instances or audio threads. A plug-in's output must
// never depend on when a job finishes; only a driver with its own non-realtime loop (render, a lab
// tool, an export) may wait for jobs before rendering a block, with waitIdle.
//
// What the pool guarantees a job. It runs on a pool thread, never registered as realtime, with the
// floating-point control state (MXCSR on x86-64, FPCR on ARM64) the thread started with, which is
// restored after every job; a job that changed it is reported in checked builds. A job may open a
// realtime scope for an offline render and must close it before it returns: a thread left
// registered is reported in checked builds and unregistered. A job's captures are destroyed on its
// thread before it counts as finished, so once waitIdle or closeWith has seen a job finish, nothing
// of it is left.
//
// Threads: every member is non-realtime. submit, batch, cancel and cancelPending may be called from
// any non-realtime thread, jobs included. open, waitIdle, closeWith and the destructor are refused
// on a pool thread, because each could wait for the job that called it (checked builds report the
// call). The owner must not race closeWith, a move or the destructor with its own other calls.

namespace keel::base {

enum class JobPriority : uint8_t {
    Background, ///< preparation and analysis nobody is waiting for
    Normal,     ///< short interactive work; starts before any Background job
};

struct JobGroupOptions {
    /// Jobs of this group that may run at once; clamped to 1..the pool's thread count.
    uint32_t maxConcurrent = 1;
    /// What the destructor passes to closeWith().
    Milliseconds closeDeadline = Milliseconds{2000};
};

/// What a running job can ask about itself. Both reads are realtime-safe, so a job may call them
/// inside a realtime scope it opened for an offline render.
class JobContext {
public:
    /// The pool builds one for every run; a test may build one to call a job directly.
    JobContext(const std::atomic<bool>& cancelled, uint32_t slot) noexcept
        : cancelled_(cancelled), slot_(slot) {}
    JobContext(const JobContext&) = delete;
    JobContext& operator=(const JobContext&) = delete;

    /// True once a cancel of the job's group or batch, or the group's close, has reached it. A
    /// cancel reaches only the jobs submitted before it.
    [[nodiscard]] bool cancelled() const noexcept KEEL_RT {
        return cancelled_.load(std::memory_order_acquire);
    }
    /// 0..maxConcurrent-1, unique among the group's running jobs: an index for per-slot scratch,
    /// such as one offline engine per slot, without thread-local storage.
    [[nodiscard]] uint32_t slot() const noexcept KEEL_RT { return slot_; }

private:
    const std::atomic<bool>& cancelled_;
    uint32_t slot_;
};

/// A job: move-only, `void(JobContext&) noexcept`, owning its captures.
using MoveOnlyJob = OwnedFunction<void(JobContext&) noexcept>;

/// Names a subset of one group's jobs, so that part of the group's work can be cancelled. A plain
/// copyable id: submit copies it, and destroying a JobBatch neither dangles nor cancels anything.
/// A default JobBatch names no batch.
class JobBatch {
public:
    constexpr JobBatch() noexcept = default;

    [[nodiscard]] constexpr bool isSet() const noexcept { return id_ != 0; }
    friend constexpr bool operator==(const JobBatch&, const JobBatch&) noexcept = default;

private:
    friend class JobGroup;
    constexpr JobBatch(uint64_t group, uint64_t id) noexcept : group_(group), id_(id) {}

    uint64_t group_ = 0; ///< the serial of the group that made it; serials are never reused
    uint64_t id_ = 0;    ///< 1, 2, ... within that group; 0 names no batch
};

namespace detail {
struct JobGroupState;
} // namespace detail

/// One owner's jobs on the shared pool. Move-only; a default-constructed or moved-from group is
/// closed. The destructor calls closeWith() with the group's closeDeadline.
///
/// Owned by an instance, an editor or a tool's run, and closed by that owner's destructor, which a
/// host calls outside the loader lock. Never keep one in a static object of a plug-in: a DLL's
/// static destructors run under the loader lock, where the last close's join cannot complete
/// (docs/reviews/2026-09-24-unload measured it time out).
class JobGroup {
public:
    /// Opens a group, starting the pool when no other group is open. When the last group's close is
    /// joining the threads at that moment, or the threads are retiring after the last group was
    /// destroyed on one of them, it waits for them to finish their jobs first. Refused on a pool
    /// thread (WrongThread); OutOfMemory or SystemCall when the pool cannot start.
    [[nodiscard]] static Result<JobGroup> open(const NonRealtime& nrt,
                                               const JobGroupOptions& options = {}) noexcept;

    JobGroup() noexcept = default;
    JobGroup(JobGroup&& other) noexcept;
    JobGroup& operator=(JobGroup&& other) noexcept; ///< closes this group first, as the destructor would
    JobGroup(const JobGroup&) = delete;
    JobGroup& operator=(const JobGroup&) = delete;
    /// closeWith(closeDeadline). On a pool thread - a job held the last owner of this group's owner -
    /// it cannot wait: the pending jobs are dropped, the running ones flagged, checked builds report
    /// it, and when it was the last group the pool's threads leave once idle instead of being joined.
    ~JobGroup();

    [[nodiscard]] bool isOpen() const noexcept { return state_ != nullptr; }
    /// The concurrency the group was opened with, after clamping; 0 when closed.
    [[nodiscard]] uint32_t maxConcurrent() const noexcept;

    /// A new batch of this group (an invalid one when the group is closed).
    [[nodiscard]] JobBatch batch(const NonRealtime& nrt) noexcept;

    /// Queues `job` behind the group's earlier jobs of the same priority. Errors: InvalidArgument for
    /// an empty job (one whose captures could not be allocated is empty) or a batch of another group;
    /// NotPrepared when the group is closed; OutOfMemory; WrongThread on a realtime thread, which is
    /// refused before any lock is taken and reported through the RT guard as a blocking call. A job
    /// that was not queued is destroyed before submit returns.
    [[nodiscard]] Status submit(const NonRealtime& nrt, MoveOnlyJob job,
                                JobPriority priority = JobPriority::Normal, JobBatch batch = {}) noexcept;

    /// Drops the batch's pending jobs, destroying them on this thread, and flags its running ones.
    /// Reaches only jobs submitted before it, so the same batch may be submitted to again at once.
    /// A batch whose jobs have all finished, or one of another group, is left alone.
    void cancel(const NonRealtime& nrt, const JobBatch& batch) noexcept;
    /// As cancel(), for every job of the group.
    void cancelPending(const NonRealtime& nrt) noexcept;

    /// Waits up to `deadline` for the group to have no pending and no running job; true once it
    /// has. Refused on a pool thread: false at once, reported in checked builds. A closed group has
    /// nothing left to wait for and returns true at once; a job its close left running is waited
    /// for only by the process's last close.
    [[nodiscard]] bool waitIdle(const NonRealtime& nrt, Milliseconds deadline) noexcept;

    /// Closes the group: its pending jobs are dropped, its running ones flagged, and then
    /// - when other groups are still open, it waits up to `deadline` for the running jobs and
    ///   reports Timeout on an overrun; the pool finishes such a job, which owns what it touches, and
    ///   discards the group's state when it has;
    /// - when it is the last open group, it waits for every running job in the pool, including jobs
    ///   that earlier closes left running, whatever the deadline, then joins the pool's threads, and
    ///   reports Timeout if that took longer than `deadline`.
    /// Refused on a pool thread: WrongThread, and the group stays open. A closed group closes at once.
    [[nodiscard]] Status closeWith(const NonRealtime& nrt, Milliseconds deadline) noexcept;

private:
    explicit JobGroup(detail::JobGroupState* state) noexcept : state_(state) {}
    void closeFromDestructor() noexcept;

    detail::JobGroupState* state_ = nullptr;
};

} // namespace keel::base
