#include <keel/rt/task_set.hpp>

#include <keel/base/clock.hpp>
#include <keel/rt/wake.hpp>

#include <algorithm>

namespace keel::rt {

base::Status TaskSet::configure(const base::NonRealtime& nrt, std::uint32_t taskCount, std::span<const TaskEdge> edges) {
    static_cast<void>(nrt);
    if (referenced()) {
        return base::baseError(base::BaseError::Busy, "TaskSet::configure: a job is running or a worker holds the set");
    }
    for (const TaskEdge& e : edges) {
        if (e.from >= taskCount || e.to >= taskCount || e.from == e.to) {
            return base::baseError(base::BaseError::InvalidArgument, "TaskSet::configure: edge out of range");
        }
    }
    // Longest path from a source (Kahn's order), which is the level.
    std::vector<std::uint32_t> remaining(taskCount, 0);
    std::vector<std::vector<std::uint32_t>> successors(taskCount);
    for (const TaskEdge& e : edges) {
        ++remaining[e.to];
        successors[e.from].push_back(e.to);
    }
    std::vector<std::uint32_t> level(taskCount, 0);
    std::vector<std::uint32_t> ready;
    for (std::uint32_t t = 0; t < taskCount; ++t) {
        if (remaining[t] == 0) {
            ready.push_back(t);
        }
    }
    std::uint32_t visited = 0;
    std::uint32_t maxLevel = 0;
    while (!ready.empty()) {
        const std::uint32_t t = ready.back();
        ready.pop_back();
        ++visited;
        for (const std::uint32_t s : successors[t]) {
            level[s] = std::max(level[s], level[t] + 1);
            maxLevel = std::max(maxLevel, level[s]);
            if (--remaining[s] == 0) {
                ready.push_back(s);
            }
        }
    }
    if (visited != taskCount) {
        return base::baseError(base::BaseError::InvalidArgument, "TaskSet::configure: the dependencies form a cycle");
    }
    if (maxLevel + 1 > kMaxLevels) {
        return base::baseError(base::BaseError::InvalidArgument, "TaskSet::configure: too many levels");
    }
    taskCount_ = taskCount;
    taskLevel_ = level;
    const std::uint32_t levelCount = taskCount > 0 ? maxLevel + 1 : 0;
    levels_.assign(levelCount, Level{});
    for (std::uint32_t t = 0; t < taskCount; ++t) {
        ++levels_[level[t]].count;
    }
    std::uint32_t start = 0;
    for (Level& l : levels_) {
        l.start = start;
        start += l.count;
    }
    order_.assign(taskCount, 0);
    std::vector<std::uint32_t> fill(levelCount, 0);
    for (std::uint32_t t = 0; t < taskCount; ++t) { // task order within a level: by index
        order_[levels_[level[t]].start + fill[level[t]]++] = t;
    }
    states_ = std::vector<LevelState>(levelCount);
    return base::Status::success();
}

std::span<const std::uint32_t> TaskSet::levelTasks(std::uint32_t level) const noexcept {
    if (level >= levels_.size()) {
        return {};
    }
    return std::span<const std::uint32_t>(order_.data() + levels_[level].start, levels_[level].count);
}

bool TaskSet::hasRunningTasks() const noexcept KEEL_RT {
    for (std::size_t l = 0; l < levels_.size(); ++l) {
        const std::uint32_t claimed = std::min(states_[l].next.load(std::memory_order_acquire), levels_[l].count);
        if (states_[l].done.load(std::memory_order_acquire) < claimed) {
            return true;
        }
    }
    return false;
}

bool TaskSet::begin(TaskFunction function, std::uint64_t giveUpAtNanos) noexcept KEEL_RT {
    // Phase 1: the transition. From here a participant entering for the previous job leaves.
    //
    // This store and phase 2's loads of active_ are sequentially consistent, and so are run()'s
    // increment of active_ and its load of the job number; acquire and release are not enough. Each
    // side writes one variable and then reads the other's - store buffering, the Dekker shape - and
    // acquire/release orders neither store before the load that follows it, so both loads may miss
    // both stores: on x86 the store waits in the core's store buffer while the load executes. begin()
    // would then read no participant while a late one read the old job number, passed run()'s check
    // and worked inside the job being reset: it claimed the new job's tasks before the levels they
    // depend on had run and ran them for a job it never entered, and a completion it counted could be
    // lost to the reset. With all four in the one total order, either the late participant's load
    // sees the transition and it leaves, or begin's load sees its increment and waits for it to go. On
    // x86 this store becomes an XCHG, once per block; run()'s side compiles as before (a locked
    // increment, then a plain load). keel/rt/tests/task_set_transition_test.cpp reproduced it with
    // release here.
    const std::uint64_t previous = job_.load(std::memory_order_acquire) & ~std::uint64_t{1};
    job_.store(previous | 1, std::memory_order_seq_cst);
    // Phase 2: wait for the previous job's participants to be gone (they leave as soon as the
    // job is complete, which it is unless a worker stalled). Bounded by the clock, read every 64
    // spins as the other waits here do, and only once somebody is seen: the common block reads no
    // clock.
    std::uint32_t spins = 0;
    std::uint64_t giveUpAt = giveUpAtNanos;
    while (active_.load(std::memory_order_seq_cst) != 0) {
        spinPause();
        if ((++spins & 63u) == 0) {
            const std::uint64_t now = base::monotonicNanos();
            if (giveUpAt == 0) {
                giveUpAt = now + kDefaultEnterWaitNanos;
            } else if (now > giveUpAt) {
                job_.store(previous, std::memory_order_release); // back to the previous job: nothing changed
                return false;
            }
        }
    }
    // Phase 3: no participant can touch the counters now: reset and publish the new job.
    function_ = function;
    abandoned_.store(false, std::memory_order_relaxed);
    for (LevelState& s : states_) {
        s.next.store(0, std::memory_order_relaxed);
        s.done.store(0, std::memory_order_relaxed);
    }
    job_.store(previous + 2, std::memory_order_release);
    return true;
}

bool TaskSet::run(std::uint32_t worker, Realtime& rt, std::uint64_t deadlineNanos, std::uint64_t job) noexcept {
    active_.fetch_add(1, std::memory_order_seq_cst); // sequentially consistent with the load below: begin() says why
    if (job_.load(std::memory_order_seq_cst) != job) {
        active_.fetch_sub(1, std::memory_order_acq_rel); // late for a finished job, or a job is starting
        return true;
    }
    bool completed = true;
    for (std::size_t l = 0; l < levels_.size(); ++l) {
        const Level& level = levels_[l];
        LevelState& state = states_[l];
        for (;;) {
            const std::uint32_t i = state.next.fetch_add(1, std::memory_order_acq_rel);
            if (i >= level.count) {
                break;
            }
            const std::uint32_t task = order_[level.start + i];
            if (function_.run != nullptr && !abandoned_.load(std::memory_order_acquire)) {
                function_.run(function_.context, task, worker, rt);
            }
            state.done.fetch_add(1, std::memory_order_acq_rel);
        }
        // The level's other tasks are with other participants: wait, bounded by the deadline.
        std::uint32_t spins = 0;
        while (state.done.load(std::memory_order_acquire) < level.count) {
            spinPause();
            if (deadlineNanos != 0 && (++spins & 63u) == 0 && base::monotonicNanos() > deadlineNanos) {
                if (state.done.load(std::memory_order_acquire) >= level.count) {
                    break; // completed while the clock was read
                }
                abandoned_.store(true, std::memory_order_release); // before leaving: every participant stops running tasks
                completed = false;
                break;
            }
        }
        if (!completed) {
            break;
        }
    }
    // The result is job-wide: a participant that timed out at a barrier cancelled the tasks after
    // it for everyone, so no participant may report the job complete.
    if (abandoned_.load(std::memory_order_acquire)) {
        completed = false;
    }
    active_.fetch_sub(1, std::memory_order_acq_rel);
    return completed;
}

void TaskSet::runIndexed(std::uint32_t level, std::uint32_t index, std::uint32_t worker, Realtime& rt) noexcept {
    if (level >= levels_.size() || index >= levels_[level].count) {
        return;
    }
    active_.fetch_add(1, std::memory_order_acq_rel);
    const std::uint32_t task = order_[levels_[level].start + index];
    if (function_.run != nullptr && !abandoned_.load(std::memory_order_acquire)) {
        function_.run(function_.context, task, worker, rt);
    }
    states_[level].done.fetch_add(1, std::memory_order_acq_rel);
    active_.fetch_sub(1, std::memory_order_acq_rel);
}

void TaskSet::closeLevel(std::uint32_t level) noexcept KEEL_RT {
    if (level < levels_.size()) {
        states_[level].next.store(levels_[level].count, std::memory_order_release);
    }
}

std::uint32_t TaskSet::claimed(std::uint32_t level) const noexcept KEEL_RT {
    return level < levels_.size() ? states_[level].next.load(std::memory_order_acquire) : 0;
}

std::uint32_t TaskSet::completed(std::uint32_t level) const noexcept KEEL_RT {
    return level < levels_.size() ? states_[level].done.load(std::memory_order_acquire) : 0;
}

Executor::Outcome Executor::run(TaskSet& set, WorkerSource* source, TaskFunction function, Realtime& rt, std::uint64_t budgetNanos) noexcept {
    ++stats_.blocks;
    if (set.busy() && set.hasRunningTasks()) {
        // Workers still hold tasks of the previous job (a stall): nothing may touch the set.
        ++stats_.skippedBlocks;
        return Outcome::Skipped;
    }
    // Participants that are only on their way out are given a moment by begin(): a quarter of the
    // budget at most. Until 2026-11-12 two loops gave it, here and in begin(), for 100 000 and
    // 200 000 spins: outside the budget, and for as long as the processor made a spin last.
    const std::uint64_t budget = budgetNanos != 0 ? budgetNanos : defaultBudgetNanos_;
    const std::uint64_t start = base::monotonicNanos();
    const std::uint64_t deadline = start + budget;
    bool parallel = false;
    if (!set.begin(function, start + budget / 4)) {
        ++stats_.skippedBlocks;
        return Outcome::Skipped;
    }
    const std::uint64_t job = set.job();
    if (source != nullptr && coolDownRemaining_ == 0 && set.levelCount() > 0) {
        if (source->workerCount() > 0 && source->realtimeReady()) {
            parallel = source->dispatch(set, rt);
        }
        if (!parallel) {
            ++stats_.notReady;
        }
    }
    if (coolDownRemaining_ > 0) {
        --coolDownRemaining_;
    }
    const bool completed = set.run(0, rt, deadline, job); // bounded on the serial path too: a stale participant must not hang the audio thread
    if (parallel) {
        ++stats_.parallelBlocks;
    } else {
        ++stats_.serialBlocks;
    }
    if (!completed) {
        ++stats_.abandonedBlocks;
        coolDownRemaining_ = coolDownBlocks_;
        return Outcome::Abandoned;
    }
    // Every task ran; the workers this block dispatched may still be leaving run() and releasing the
    // set. They are given a moment, so that the next block finds the set free and the pool back - a
    // moment, and only when this block dispatched. Until 2026-11-12 the wait ran to the deadline on
    // every block: with the budget the Instance gives, the whole block period. A worker the scheduler
    // held for a time T then cost the audio thread T of blocks that each returned a full period late
    // with their output ready all along - the serial ones too, since the pool refuses a dispatch
    // while a worker is out and the wait did not ask whether one had been made (found by reading, in
    // the review's second pass). A worker later than the moment costs the next block its workers,
    // which is what the pool's refusal is for.
    if (parallel) {
        const std::uint64_t moment = leaveWaitNanos_ != 0 ? leaveWaitNanos_ : budget / 8;
        const std::uint64_t leaveBy = std::min(deadline, base::monotonicNanos() + moment);
        std::uint32_t spins = 0;
        while (set.referenced()) {
            spinPause();
            if ((++spins & 63u) == 0 && base::monotonicNanos() > leaveBy) {
                break;
            }
        }
    }
    return Outcome::Completed;
}

} // namespace keel::rt
