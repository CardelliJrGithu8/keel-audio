#include <keel/base/job_group.hpp>

#include "job_pool_internal.hpp"

#include <keel/base/rt_guard.hpp>
#include <keel/base/rt_registry.hpp>

#include <new>
#include <utility>

// The owner's side of the job pool (docs/adr/0050-background-jobs.md). The pool's threads, their
// lifetime and the queue are in job_pool.cpp.

namespace keel::base {

Result<JobGroup> JobGroup::open(const NonRealtime& nrt, const JobGroupOptions& options) noexcept {
    // A group opened in a job could only be closed from a pool thread, which rule 6 refuses, and an
    // open waiting for the last close's join would wait for the job that is asking.
    if (detail::onPoolThread()) {
        detail::reportJobMisuse("JobGroup::open on a pool thread (ADR-0050 rule 6)");
        return baseError(BaseError::WrongThread, "JobGroup::open on a pool thread");
    }
    Result<detail::JobGroupState*> state = detail::openGroup(nrt, options);
    if (!state.ok()) {
        return state.error();
    }
    return JobGroup(state.value());
}

JobGroup::JobGroup(JobGroup&& other) noexcept : state_(std::exchange(other.state_, nullptr)) {}

JobGroup& JobGroup::operator=(JobGroup&& other) noexcept {
    if (this != &other) {
        closeFromDestructor();
        state_ = std::exchange(other.state_, nullptr);
    }
    return *this;
}

JobGroup::~JobGroup() { closeFromDestructor(); }

void JobGroup::closeFromDestructor() noexcept {
    detail::JobGroupState* state = std::exchange(state_, nullptr);
    if (state == nullptr) {
        return;
    }
    if (detail::onPoolThread()) {
        // A job held the last owner of this group's owner. Waiting here would wait for that job,
        // and joining would join this thread, so the group is withdrawn without either (rule 6).
        detail::reportJobMisuse("a JobGroup was destroyed on a pool thread: its jobs were cancelled, "
                                "not waited for (ADR-0050 rule 6)");
        detail::abandonGroup(*state);
        return;
    }
    const NonRealtime nrt;
    static_cast<void>(detail::closeGroup(nrt, *state, state->closeDeadline));
}

uint32_t JobGroup::maxConcurrent() const noexcept { return state_ != nullptr ? state_->maxConcurrent : 0u; }

JobBatch JobGroup::batch(const NonRealtime& nrt) noexcept {
    static_cast<void>(nrt);
    if (state_ == nullptr) {
        return {};
    }
    detail::JobPoolState& pool = detail::jobPoolState();
    LockGuard lock(pool.mutex);
    return JobBatch(state_->serial, ++state_->lastBatch);
}

Status JobGroup::submit(const NonRealtime& nrt, MoveOnlyJob job, JobPriority priority,
                        JobBatch batch) noexcept {
    static_cast<void>(nrt);
    // Before anything that could block: a realtime caller is refused, never kept waiting (RS-13),
    // and the RT guard reports it as the blocking call it would have been.
    if (rtreg::isCurrentThreadRealtime()) {
        guard::check(guard::Violation::Blocking);
        return baseError(BaseError::WrongThread, "JobGroup::submit on a realtime thread");
    }
    if (!job) {
        return baseError(BaseError::InvalidArgument,
                         "JobGroup::submit: an empty job (or its captures could not be allocated)");
    }
    if (priority != JobPriority::Normal && priority != JobPriority::Background) {
        return baseError(BaseError::InvalidArgument, "JobGroup::submit: unknown priority");
    }
    if (state_ == nullptr) {
        return baseError(BaseError::NotPrepared, "JobGroup::submit: the group is closed");
    }
    if (batch.isSet() && batch.group_ != state_->serial) {
        return baseError(BaseError::InvalidArgument, "JobGroup::submit: a batch of another group");
    }
    auto* record = new (std::nothrow) detail::JobRecord();
    if (record == nullptr) {
        return baseError(BaseError::OutOfMemory, "JobGroup::submit: no memory for the job");
    }
    record->job = std::move(job);
    record->group = state_;
    record->batch = batch.id_;
    record->priority = priority;
    {
        detail::JobPoolState& pool = detail::jobPoolState();
        LockGuard lock(pool.mutex);
        if (!state_->closed) {
            detail::enqueueLocked(pool, *record);
            return Status::success();
        }
    }
    delete record; // outside the lock: the job's captures run their owner's code
    return baseError(BaseError::NotPrepared, "JobGroup::submit: the group is closed");
}

void JobGroup::cancel(const NonRealtime& nrt, const JobBatch& batch) noexcept {
    static_cast<void>(nrt);
    if (state_ == nullptr || !batch.isSet() || batch.group_ != state_->serial) {
        return;
    }
    detail::JobRecord* dropped = nullptr;
    {
        detail::JobPoolState& pool = detail::jobPoolState();
        LockGuard lock(pool.mutex);
        dropped = detail::withdrawLocked(pool, *state_, false, batch.id_);
    }
    detail::destroyRecords(dropped);
}

void JobGroup::cancelPending(const NonRealtime& nrt) noexcept {
    static_cast<void>(nrt);
    if (state_ == nullptr) {
        return;
    }
    detail::JobRecord* dropped = nullptr;
    {
        detail::JobPoolState& pool = detail::jobPoolState();
        LockGuard lock(pool.mutex);
        dropped = detail::withdrawLocked(pool, *state_, true, 0);
    }
    detail::destroyRecords(dropped);
}

bool JobGroup::waitIdle(const NonRealtime& nrt, Milliseconds deadline) noexcept {
    static_cast<void>(nrt);
    if (state_ == nullptr) {
        return true;
    }
    if (detail::onPoolThread()) {
        detail::reportJobMisuse("JobGroup::waitIdle on a pool thread: it could wait for its own job "
                                "(ADR-0050 rule 6)");
        return false;
    }
    return detail::waitGroupIdle(*state_, deadline);
}

Status JobGroup::closeWith(const NonRealtime& nrt, Milliseconds deadline) noexcept {
    if (state_ == nullptr) {
        return Status::success();
    }
    if (detail::onPoolThread()) {
        detail::reportJobMisuse("JobGroup::closeWith on a pool thread: it would wait for its own job, "
                                "and the last close would join its own thread (ADR-0050 rule 6)");
        return baseError(BaseError::WrongThread, "JobGroup::closeWith on a pool thread");
    }
    return detail::closeGroup(nrt, *std::exchange(state_, nullptr), deadline);
}

} // namespace keel::base
