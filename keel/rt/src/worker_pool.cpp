#include <keel/rt/worker_pool.hpp>

#include <keel/base/clock.hpp>
#include <keel/rt/wake.hpp>

#include <algorithm>
#include <cstdio>

namespace keel::rt {

WorkerPool::WorkerPool(const base::NonRealtime& nrt) noexcept { static_cast<void>(nrt); }

WorkerPool::~WorkerPool() {
    if (running()) {
        const base::NonRealtime nrt;
        stop(nrt);
    }
}

base::Status WorkerPool::start(const base::NonRealtime& nrt, const Config& config) {
    if (running()) {
        return base::baseError(base::BaseError::Busy, "WorkerPool::start: already running");
    }
    config_ = config;
    config_.workers = std::clamp<std::uint32_t>(config.workers, 1, kMaxWorkers);
    config_.barrierNanos = std::min(config.barrierNanos != 0 ? config.barrierNanos : Config{}.barrierNanos, kMaxBarrierNanos);
    stopping_.store(false, std::memory_order_release);
    set_.store(nullptr, std::memory_order_release);
    outstanding_.store(0, std::memory_order_release);
    readyStatus_ = base::Status::success();
    const std::uint64_t dispatched = dispatches_.load(); // once, before any thread exists (Worker::served)
    for (std::uint32_t i = 0; i < config_.workers; ++i) {
        auto worker = std::make_unique<Worker>();
        worker->pool = this;
        worker->index = i + 1;
        worker->served = dispatched;
        worker->context = std::make_unique<RealtimeThreadContext>(nrt, config_.context);
        char name[32];
        const int n = std::snprintf(name, sizeof(name), "keel-worker-%u", i + 1);
        static_cast<void>(n);
        const base::Status started = worker->thread.start(nrt, name, &WorkerPool::entry, worker.get(), config_.priority);
        if (!started.ok()) {
            workers_.push_back(std::move(worker)); // joined by stop()
            stop(nrt);
            return started;
        }
        workers_.push_back(std::move(worker));
    }
    // The activation rule: every worker must hold realtime scheduling. A thread stores its
    // priority status before running its entry, and the entry raises `started` first, so the
    // status is final once every worker has started.
    bool allRealtime = config_.priority == base::ThreadPriority::Realtime;
    for (const std::unique_ptr<Worker>& w : workers_) {
        std::uint32_t waited = 0;
        while (!w->started.load(std::memory_order_acquire) && waited < 5000) {
            base::sleepMillis(nrt, 1);
            ++waited;
        }
        if (!w->thread.priorityStatus().ok()) {
            allRealtime = false;
            readyStatus_ = w->thread.priorityStatus();
        }
    }
    const bool ready = allRealtime || !config_.requireRealtime;
    if (!ready && readyStatus_.ok()) {
        readyStatus_ = base::baseError(base::BaseError::NotPrepared, "WorkerPool: the workers have no realtime scheduling");
    }
    ready_.store(ready, std::memory_order_release);
    return base::Status::success();
}

void WorkerPool::stop(const base::NonRealtime& nrt) noexcept {
    stopping_.store(true, std::memory_order_release);
    ready_.store(false, std::memory_order_release);
    epoch_.fetch_add(1, std::memory_order_acq_rel);
    wakeWorkers(epoch_);
    for (std::unique_ptr<Worker>& w : workers_) {
        if (w->thread.joinable()) {
            w->thread.join(nrt);
        }
    }
    workers_.clear();
    set_.store(nullptr, std::memory_order_release);
    // Every worker served what had been dispatched before it left (workerLoop), so this is zero
    // already - unless a dispatch overlapped the stop, which the header forbids.
    outstanding_.store(0, std::memory_order_release);
}

std::uint64_t WorkerPool::jobsRun(std::uint32_t worker) const noexcept {
    return worker < workers_.size() ? workers_[worker]->jobs.load(std::memory_order_relaxed) : 0;
}

bool WorkerPool::dispatch(TaskSet& set, Realtime& rt) noexcept {
    static_cast<void>(rt);
    if (!ready_.load(std::memory_order_acquire) || workers_.empty()) {
        return false;
    }
    // One set at a time: a worker that has not returned from the previous set (parked by the
    // scheduler before it entered run(), or still inside) keeps the pool from taking another, so
    // every worker sees every dispatch and every hold is matched by its release.
    if (outstanding_.load(std::memory_order_acquire) != 0) {
        return false;
    }
    const auto workers = static_cast<std::uint32_t>(workers_.size());
    set.hold(workers);
    outstanding_.store(workers, std::memory_order_release);
    set_.store(&set, std::memory_order_release);
    job_.store(set.job(), std::memory_order_release);
    dispatches_.fetch_add(1); // after the set and its job: a worker that sees the count sees them
    epoch_.fetch_add(1, std::memory_order_acq_rel);
    wakes_.fetch_add(1, std::memory_order_relaxed);
    wakeWorkers(epoch_);
    return true;
}

void WorkerPool::entry(void* context) noexcept {
    auto* worker = static_cast<Worker*>(context);
    worker->pool->workerLoop(*worker);
}

// The worker's loop is wake.hpp's: read the epoch, look at the mail, park on what was read. The mail
// is two things, a dispatch (a count this worker has not served yet) and the stop flag, and the order
// they are read and honoured in is what makes neither missable:
// - the epoch is read before every look, so a dispatch or a stop made after the look has moved the
//   epoch off what was read and the wait does not begin;
// - the count this worker has served starts from before its thread existed (start()), so a dispatch
//   made before the thread first ran is mail like any other;
// - the stop flag is read before the dispatch count and honoured after it. A dispatch that was
//   complete before the stop began is therefore always seen, and its set given back, before the
//   worker leaves.
// Until 2026-11-12 the worker took the epoch it found when it first ran, looked at the stop flag only
// after a change of epoch, and returned on it before taking the set. Three faults, one cause, found by
// reading in the review's second pass: a stop that came before a worker's first look left that worker
// parked and stop() in its join for good (start()'s own failure path is the likely case); a dispatch
// that came before it was never served, so the pool took no other set afterwards; and a stop that
// came between a dispatch and the worker's wake left the set held for the rest of its life - never
// reconfigured, its plans never reclaimed.
void WorkerPool::workerLoop(Worker& worker) noexcept {
    worker.started.store(true, std::memory_order_release);
    if (config_.afterStart != nullptr) {
        config_.afterStart(config_.afterStartContext, worker.index);
    }
    std::uint64_t served = worker.served;
    for (;;) {
        const std::uint64_t seen = epoch_.load(std::memory_order_acquire);
        const bool stopping = stopping_.load();
        const std::uint64_t dispatched = dispatches_.load();
        if (dispatched != served) {
            served = dispatched;
            serve(worker);
            continue;
        }
        if (stopping) {
            return;
        }
        // Spin briefly for the next block (back-to-back blocks avoid the kernel), then park.
        const std::uint64_t spinStart = base::monotonicNanos();
        const std::uint64_t spinNanos = static_cast<std::uint64_t>(config_.spinBeforeParkMicros) * 1000u;
        while (epoch_.load(std::memory_order_acquire) == seen) {
            spinPause();
            if (base::monotonicNanos() - spinStart > spinNanos) {
                parkOn(epoch_, seen);
            }
        }
    }
}

void WorkerPool::serve(Worker& worker) noexcept {
    // Never null here: dispatch() stores the set before the count this worker has just seen move.
    TaskSet* set = set_.load(std::memory_order_acquire);
    const std::uint64_t job = job_.load(std::memory_order_acquire);
    const bool proceed = config_.beforeRun == nullptr || config_.beforeRun(config_.beforeRunContext, *set, worker.index);
    if (proceed) {
        RealtimeScope scope(*worker.context);
        static_cast<void>(set->run(worker.index, scope.token(), base::monotonicNanos() + config_.barrierNanos, job)); // bounded: a starved claimer must not hold the pool
        worker.jobs.fetch_add(1, std::memory_order_release);
        // The worker reports back to the pool first (it may take another set: the executor waits for
        // the set alone, and a dispatch right after that wait must not find the pool still counting
        // this worker), then releases the set, its last touch: the set may go once every worker has
        // released it. Both happen before the scope's teardown, which the audio thread need not
        // wait for.
        outstanding_.fetch_sub(1, std::memory_order_acq_rel);
        set->release();
    } else {
        outstanding_.fetch_sub(1, std::memory_order_acq_rel);
        set->release();
    }
}

} // namespace keel::rt
