// JobGroup's queue (docs/adr/0050-background-jobs.md): order, priority and fairness between groups
// (rule 4), concurrency and slots, cancellation (rule 5), the refusals on a pool thread (rule 6),
// and what the pool restores after a job (rules 1 and 10). The pool's lifetime is in
// job_pool_test.cpp.
//
// Most of these run the pool with one thread and hold it with a gate job while the rest is
// submitted, so that what starts next is decided by the queue alone and not by timing.

#include <keel/base/clock.hpp>
#include <keel/base/job_group.hpp>
#include <keel/base/job_pool.hpp>
#include <keel/base/rt_guard.hpp>
#include <keel/base/rt_registry.hpp>
#include <keel/testing/test.hpp>

#include "job_test_support.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <utility>

#if KEEL_ARCH_X64
#if KEEL_COMPILER_MSVC
#include <intrin.h>
#else
#include <xmmintrin.h>
#endif
#endif

using namespace keel::base;
using namespace keel::base::jobtest;

namespace {

/// For a close, which waits for the group's running jobs: a bound no scheduler delay reaches.
constexpr Milliseconds kLongWait{kNoSchedulerDelayReachesMs};

JobPoolOptions oneThread() noexcept {
    JobPoolOptions options;
    options.threads = 1;
    return options;
}

JobGroup openOrClosed(const NonRealtime& nrt, uint32_t maxConcurrent = 1) noexcept {
    JobGroupOptions options;
    options.maxConcurrent = maxConcurrent;
    Result<JobGroup> opened = JobGroup::open(nrt, options);
    return opened.ok() ? std::move(opened).value() : JobGroup{};
}

/// State a test shares with its jobs. Jobs hold it by shared ownership (rule 3), so an early return
/// from a failed check can never leave a job pointing into a finished test.
struct Shared {
    Gate gate;
    StartLog log;
    std::atomic<uint32_t> ran{0};
    std::atomic<uint32_t> destroyedUnrun{0};
    std::atomic<int> flagsSeen[8]; ///< -1 until a job stores what it saw

    Shared() noexcept {
        for (std::atomic<int>& flag : flagsSeen) {
            flag.store(-1, std::memory_order_relaxed);
        }
    }
};

/// A job that notes its label when it starts.
MoveOnlyJob noting(const std::shared_ptr<Shared>& shared, int label) noexcept {
    return [shared, label](JobContext&) noexcept { shared->log.note(label); };
}

/// A job that waits at the gate, then records whether it had been cancelled meanwhile in flagsSeen[flag].
MoveOnlyJob gated(const std::shared_ptr<Shared>& shared, int flag) noexcept {
    return [shared, flag](JobContext& job) noexcept {
        static_cast<void>(shared->gate.pass());
        shared->flagsSeen[flag].store(job.cancelled() ? 1 : 0, std::memory_order_release);
    };
}

/// Owned by a job's capture: counts the jobs that ran, and those destroyed without running.
struct Witness {
    std::shared_ptr<Shared> shared;
    bool invoked = false;

    explicit Witness(std::shared_ptr<Shared> s) noexcept : shared(std::move(s)) {}
    Witness(Witness&& other) noexcept : shared(std::move(other.shared)), invoked(other.invoked) {}
    Witness& operator=(Witness&&) = delete;
    ~Witness() {
        if (shared != nullptr && !invoked) {
            shared->destroyedUnrun.fetch_add(1, std::memory_order_acq_rel);
        }
    }
};

MoveOnlyJob witnessed(const std::shared_ptr<Shared>& shared, int label) noexcept {
    return [witness = Witness(shared), label](JobContext&) mutable noexcept {
        witness.invoked = true;
        witness.shared->ran.fetch_add(1, std::memory_order_acq_rel);
        witness.shared->log.note(label);
    };
}

void printLog(const StartLog& log) noexcept {
    std::printf("    started:");
    for (uint32_t i = 0; i < log.size(); ++i) {
        std::printf(" %d", log.labels[i]);
    }
    std::printf("\n");
}

} // namespace

KEEL_TEST(jobs_start_normal_before_background_and_groups_take_turns) {
    const NonRealtime nrt;
    PoolSetup setup(nrt, oneThread());
    KEEL_REQUIRE(setup.ok());
    auto shared = std::make_shared<Shared>();
    JobGroup holder = openOrClosed(nrt);
    JobGroup a = openOrClosed(nrt);
    JobGroup b = openOrClosed(nrt);
    KEEL_REQUIRE(holder.isOpen() && a.isOpen() && b.isOpen());

    // The only thread waits at the gate while everything else is queued.
    KEEL_REQUIRE(holder.submit(nrt, gated(shared, 0)).ok());
    KEEL_REQUIRE(eventually([&shared] { return shared->gate.waiting.load() == 1; }));
    // Labels: 100s are A's Normal jobs, 200s A's Background, 300s B's Normal, 400s B's Background.
    bool queued = true;
    for (int i = 0; i < 5; ++i) {
        queued = queued && a.submit(nrt, noting(shared, 200 + i), JobPriority::Background).ok();
    }
    for (int i = 0; i < 5; ++i) {
        queued = queued && b.submit(nrt, noting(shared, 300 + i), JobPriority::Normal).ok();
    }
    for (int i = 0; i < 5; ++i) {
        queued = queued && a.submit(nrt, noting(shared, 100 + i), JobPriority::Normal).ok();
    }
    for (int i = 0; i < 5; ++i) {
        queued = queued && b.submit(nrt, noting(shared, 400 + i), JobPriority::Background).ok();
    }
    KEEL_REQUIRE(queued);
    shared->gate.open();
    KEEL_REQUIRE(becomesIdle(nrt, a));
    KEEL_REQUIRE(becomesIdle(nrt, b));
    printLog(shared->log);
    KEEL_REQUIRE_EQ(shared->log.size(), 20u);

    // Every Normal job started before any Background job, whatever the order of submission.
    uint32_t lastNormal = 0;
    uint32_t firstBackground = 20;
    for (uint32_t i = 0; i < 20; ++i) {
        const int label = shared->log.labels[i];
        const bool normal = label < 200 || (label >= 300 && label < 400);
        lastNormal = normal ? i : lastNormal;
        firstBackground = !normal && firstBackground == 20 ? i : firstBackground;
    }
    KEEL_CHECK(lastNormal < firstBackground);
    // Within a group and a priority, submission order.
    for (int series : {100, 200, 300, 400}) {
        int nextExpected = series;
        bool ordered = true;
        for (uint32_t i = 0; i < 20; ++i) {
            const int label = shared->log.labels[i];
            if (label >= series && label < series + 100) {
                ordered = ordered && label == nextExpected;
                nextExpected = label + 1;
            }
        }
        KEEL_CHECK(ordered);
    }
    // Groups take turns: with both groups waiting at one priority, never the same group twice running.
    uint32_t repeats = 0;
    for (uint32_t i = 1; i < 20; ++i) {
        const int group = shared->log.labels[i] / 100;
        const int before = shared->log.labels[i - 1] / 100;
        const bool samePriority = (group % 2) == (before % 2);
        repeats += (samePriority && group == before) ? 1u : 0u;
    }
    KEEL_CHECK_EQ(repeats, 0u);
    // B queued its Normal work first, so it had the first turn; A queued its Background work first.
    const std::array<int, 20> expected = {300, 100, 301, 101, 302, 102, 303, 103, 304, 104,
                                          200, 400, 201, 401, 202, 402, 203, 403, 204, 404};
    bool exact = true;
    for (uint32_t i = 0; i < 20; ++i) {
        exact = exact && shared->log.labels[i] == expected[i];
    }
    KEEL_CHECK(exact);
}

KEEL_TEST(jobs_a_group_that_floods_the_queue_does_not_starve_one_that_submits_once) {
    const NonRealtime nrt;
    PoolSetup setup(nrt, oneThread());
    KEEL_REQUIRE(setup.ok());
    auto shared = std::make_shared<Shared>();
    JobGroup holder = openOrClosed(nrt);
    JobGroup flood = openOrClosed(nrt);
    JobGroup single = openOrClosed(nrt);
    KEEL_REQUIRE(holder.isOpen() && flood.isOpen() && single.isOpen());
    KEEL_REQUIRE(holder.submit(nrt, gated(shared, 0)).ok());
    KEEL_REQUIRE(eventually([&shared] { return shared->gate.waiting.load() == 1; }));
    bool queued = true;
    for (int i = 0; i < 200; ++i) {
        queued = queued && flood.submit(nrt, noting(shared, i)).ok();
    }
    queued = queued && single.submit(nrt, noting(shared, 999)).ok();
    KEEL_REQUIRE(queued);
    shared->gate.open();
    KEEL_REQUIRE(becomesIdle(nrt, flood));
    KEEL_REQUIRE(becomesIdle(nrt, single));
    const int position = shared->log.positionOf(999);
    std::printf("    the single job started at position %d of %u\n", position, shared->log.size());
    // One flood job had its turn first (the flood queued first); then the single group's turn came.
    KEEL_CHECK_EQ(position, 1);
    KEEL_CHECK_EQ(shared->log.size(), 201u);
}

namespace {

struct Concurrency {
    uint32_t limit = 2;
    std::atomic<uint32_t> running{0};
    std::atomic<uint32_t> peak{0};
    std::atomic<uint64_t> slotsHeld{0};
    std::atomic<uint32_t> collisions{0};
    std::atomic<uint32_t> outOfRange{0};
    std::atomic<uint32_t> finished{0};
    std::atomic<bool> sawTwo{false};
    std::atomic<uint64_t> firstStart{0}; ///< when the group's first job started
};

/// Stays until two of its group have been seen running at once and 20 ms more have passed, so that
/// a third job started against the limit would overlap it; leaves at once if one does. Waiting for a
/// second job to start is waiting for the work, so the group has a bound no scheduler delay reaches,
/// counted once from its first job's start: with the 5 s each job had of its own until 2026-10-14, a
/// job could leave before load let its partner start and the peak would read 1, and a pool that runs
/// one job at a time now costs one minute rather than eight.
MoveOnlyJob overlapping(const std::shared_ptr<Concurrency>& probe) noexcept {
    return [probe](JobContext& job) noexcept {
        uint64_t unset = 0;
        static_cast<void>(probe->firstStart.compare_exchange_strong(unset, monotonicNanos(),
                                                                    std::memory_order_acq_rel));
        const uint32_t now = probe->running.fetch_add(1, std::memory_order_acq_rel) + 1;
        uint32_t peak = probe->peak.load(std::memory_order_acquire);
        while (now > peak && !probe->peak.compare_exchange_weak(peak, now, std::memory_order_acq_rel)) {
        }
        if (now >= 2) {
            probe->sawTwo.store(true, std::memory_order_release);
        }
        const uint32_t slot = job.slot();
        probe->outOfRange.fetch_add(slot >= probe->limit ? 1u : 0u, std::memory_order_acq_rel);
        const uint64_t bit = uint64_t{1} << (slot & 63u);
        if ((probe->slotsHeld.fetch_or(bit, std::memory_order_acq_rel) & bit) != 0) {
            probe->collisions.fetch_add(1, std::memory_order_acq_rel);
        }
        const uint64_t start = monotonicNanos();
        const double spent = elapsedMs(probe->firstStart.load(std::memory_order_acquire));
        const double left = static_cast<double>(kNoSchedulerDelayReachesMs) - spent;
        static_cast<void>(eventually(
            [&probe, start] {
                return probe->running.load(std::memory_order_acquire) > probe->limit ||
                       (probe->sawTwo.load(std::memory_order_acquire) && elapsedMs(start) >= 20.0);
            },
            left > 0.0 ? static_cast<uint32_t>(left) : 0u));
        probe->slotsHeld.fetch_and(~bit, std::memory_order_acq_rel);
        probe->running.fetch_sub(1, std::memory_order_acq_rel);
        probe->finished.fetch_add(1, std::memory_order_acq_rel);
    };
}

} // namespace

KEEL_TEST(jobs_run_at_most_max_concurrent_at_once_with_unique_slots) {
    const NonRealtime nrt;
    JobPoolOptions four;
    four.threads = 4;
    PoolSetup setup(nrt, four);
    KEEL_REQUIRE(setup.ok());
    const uint32_t threads = JobPool::snapshot(nrt).threads;
    if (threads < 3) {
        KEEL_SKIP("fewer than three hardware threads: a third concurrent job could not be seen");
    }
    auto probe = std::make_shared<Concurrency>();
    JobGroup group = openOrClosed(nrt, 2);
    KEEL_REQUIRE(group.isOpen());
    KEEL_CHECK_EQ(group.maxConcurrent(), 2u);
    bool queued = true;
    for (int i = 0; i < 8; ++i) {
        queued = queued && group.submit(nrt, overlapping(probe)).ok();
    }
    KEEL_REQUIRE(queued);
    KEEL_REQUIRE(becomesIdle(nrt, group));
    std::printf("    %u threads, maxConcurrent 2: peak %u running at once, %u slot collisions\n", threads,
                probe->peak.load(), probe->collisions.load());
    KEEL_CHECK_EQ(probe->finished.load(), 8u);
    KEEL_CHECK_EQ(probe->peak.load(), 2u); // two at once, and never three
    KEEL_CHECK_EQ(probe->collisions.load(), 0u);
    KEEL_CHECK_EQ(probe->outOfRange.load(), 0u);

    // maxConcurrent is clamped to the pool's threads, and 0 means 1.
    JobGroup wide = openOrClosed(nrt, 1000);
    JobGroup zero = openOrClosed(nrt, 0);
    KEEL_CHECK_EQ(wide.maxConcurrent(), threads);
    KEEL_CHECK_EQ(zero.maxConcurrent(), 1u);
}

KEEL_TEST(jobs_wait_idle_and_close_cover_every_running_job_of_the_group) {
    const NonRealtime nrt;
    JobPoolOptions two;
    two.threads = 2;
    PoolSetup setup(nrt, two);
    KEEL_REQUIRE(setup.ok());
    struct Pair {
        std::atomic<uint32_t> running{0};
        std::atomic<uint32_t> finished{0};
        std::atomic<uint32_t> seen{0}; ///< the last round in which the test saw both jobs running
    };
    auto pair = std::make_shared<Pair>();
    // A job stays until the test has seen both jobs of its round running, then 30 ms more, so that a
    // waitIdle or a close that ignored running jobs would return before they finished. The test ends
    // the overlap, not a clock in the job. In the first version each job gave the other 5 s and the
    // test gave them 10 s to be seen together, and A Moment In Time's gate failed it there on
    // 2026-10-14 under load: one job left before the other started, or both were held off past
    // the 10 s, or the test looked too late. The log cannot say which, and none of them can happen now.
    auto lingering = [&pair](uint32_t round) -> MoveOnlyJob {
        return [pair, round](JobContext&) noexcept {
            pair->running.fetch_add(1, std::memory_order_acq_rel);
            static_cast<void>(eventually([&pair, round] { return pair->seen.load() >= round; }));
            const uint64_t start = monotonicNanos();
            static_cast<void>(eventually([start] { return elapsedMs(start) >= 30.0; }));
            pair->finished.fetch_add(1, std::memory_order_acq_rel);
            pair->running.fetch_sub(1, std::memory_order_acq_rel);
        };
    };
    JobGroup keeper = openOrClosed(nrt); // so that the close below is not the last one
    JobGroup group = openOrClosed(nrt, 2);
    KEEL_REQUIRE(keeper.isOpen() && group.isOpen());

    KEEL_REQUIRE(group.submit(nrt, lingering(1)).ok());
    KEEL_REQUIRE(group.submit(nrt, lingering(1)).ok());
    // Both running and none pending, so that only the running jobs stand between waitIdle and a
    // return (a first version of this test waited while both were still queued, and passed a
    // waitIdle that ignored running jobs, because nothing wakes a waiter when a job merely starts).
    uint64_t start = monotonicNanos();
    KEEL_REQUIRE(eventually([&pair] { return pair->running.load() == 2; }));
    const double bothAfter = elapsedMs(start);
    pair->seen.store(1);
    start = monotonicNanos();
    const bool idle = becomesIdle(nrt, group);
    const double idleAfter = elapsedMs(start);
    const uint32_t finishedAtIdle = pair->finished.load();
    KEEL_CHECK(idle);
    KEEL_CHECK_EQ(finishedAtIdle, 2u);

    KEEL_REQUIRE(group.submit(nrt, lingering(2)).ok());
    KEEL_REQUIRE(group.submit(nrt, lingering(2)).ok());
    KEEL_REQUIRE(eventually([&pair] { return pair->running.load() == 2; }));
    pair->seen.store(2);
    start = monotonicNanos();
    const Status closed = group.closeWith(nrt, kLongWait);
    const double closedAfter = elapsedMs(start);
    const uint32_t finishedAtClose = pair->finished.load();
    std::printf("    both jobs running %.1f ms after their submits; once released, waitIdle returned after "
                "%.1f ms with %u finished, and the close after %.1f ms with %u\n",
                bothAfter, idleAfter, finishedAtIdle, closedAfter, finishedAtClose);
    KEEL_CHECK(closed.ok());
    KEEL_CHECK_EQ(finishedAtClose, 4u);
}

KEEL_TEST(jobs_cancel_pending_drops_queued_jobs_and_flags_the_running_one) {
    const NonRealtime nrt;
    PoolSetup setup(nrt, oneThread());
    KEEL_REQUIRE(setup.ok());
    auto shared = std::make_shared<Shared>();
    JobGroup group = openOrClosed(nrt);
    KEEL_REQUIRE(group.isOpen());
    KEEL_REQUIRE(group.submit(nrt, gated(shared, 0)).ok());
    KEEL_REQUIRE(eventually([&shared] { return shared->gate.waiting.load() == 1; }));
    bool queued = true;
    for (int i = 0; i < 10; ++i) {
        queued = queued && group.submit(nrt, witnessed(shared, i)).ok();
    }
    KEEL_REQUIRE(queued);
    group.cancelPending(nrt);
    const uint32_t droppedAtReturn = shared->destroyedUnrun.load(); // destroyed here, before the return
    // A job submitted right after the cancel does not start cancelled.
    MoveOnlyJob later = [shared](JobContext& job) noexcept {
        shared->flagsSeen[1].store(job.cancelled() ? 1 : 0, std::memory_order_release);
        shared->log.note(77);
    };
    KEEL_REQUIRE(group.submit(nrt, std::move(later)).ok());
    shared->gate.open();
    KEEL_REQUIRE(becomesIdle(nrt, group));
    KEEL_CHECK_EQ(droppedAtReturn, 10u);
    KEEL_CHECK_EQ(shared->ran.load(), 0u);
    KEEL_CHECK_EQ(shared->flagsSeen[0].load(), 1); // the running job saw the cancel
    KEEL_CHECK_EQ(shared->flagsSeen[1].load(), 0); // the later one did not
    KEEL_CHECK_EQ(shared->log.positionOf(77), 0);
}

KEEL_TEST(jobs_cancel_of_a_batch_drops_its_pending_jobs_and_flags_its_running_one) {
    const NonRealtime nrt;
    PoolSetup setup(nrt, oneThread());
    KEEL_REQUIRE(setup.ok());
    auto shared = std::make_shared<Shared>();
    JobGroup group = openOrClosed(nrt);
    KEEL_REQUIRE(group.isOpen());
    const JobBatch x = group.batch(nrt);
    const JobBatch y = group.batch(nrt);
    const JobBatch none;
    KEEL_CHECK(x.isSet() && y.isSet());
    KEEL_CHECK_FALSE(x == y);
    KEEL_CHECK_FALSE(none.isSet());

    KEEL_REQUIRE(group.submit(nrt, gated(shared, 0), JobPriority::Normal, x).ok()); // x's running job
    KEEL_REQUIRE(eventually([&shared] { return shared->gate.waiting.load() == 1; }));
    bool queued = true;
    for (int i = 0; i < 5; ++i) {
        queued = queued && group.submit(nrt, witnessed(shared, 10 + i), JobPriority::Normal, x).ok();
        queued = queued && group.submit(nrt, witnessed(shared, 20 + i), JobPriority::Normal, y).ok();
        queued = queued && (i >= 3 || group.submit(nrt, witnessed(shared, 30 + i)).ok());
    }
    KEEL_REQUIRE(queued);
    group.cancel(nrt, x);
    const uint32_t droppedAtReturn = shared->destroyedUnrun.load();
    shared->gate.open();
    KEEL_REQUIRE(becomesIdle(nrt, group));
    printLog(shared->log);
    KEEL_CHECK_EQ(droppedAtReturn, 5u);
    KEEL_CHECK_EQ(shared->ran.load(), 8u); // y's five and the three without a batch
    uint32_t xStarted = 0;
    uint32_t othersStarted = 0;
    for (int i = 0; i < 5; ++i) {
        xStarted += shared->log.positionOf(10 + i) >= 0 ? 1u : 0u;
        othersStarted += shared->log.positionOf(20 + i) >= 0 ? 1u : 0u;
        othersStarted += i < 3 && shared->log.positionOf(30 + i) >= 0 ? 1u : 0u;
    }
    KEEL_CHECK_EQ(xStarted, 0u);
    KEEL_CHECK_EQ(othersStarted, 8u);
    KEEL_CHECK_EQ(shared->flagsSeen[0].load(), 1); // x's running job saw the cancel
}

KEEL_TEST(jobs_cancel_reaches_only_earlier_jobs_of_its_own_group_and_batch) {
    const NonRealtime nrt;
    PoolSetup setup(nrt, oneThread());
    KEEL_REQUIRE(setup.ok());
    auto shared = std::make_shared<Shared>();
    JobGroup group = openOrClosed(nrt);
    JobGroup other = openOrClosed(nrt);
    KEEL_REQUIRE(group.isOpen() && other.isOpen());
    const JobBatch x = group.batch(nrt);
    const JobBatch finishedBatch = group.batch(nrt);
    const JobBatch foreign = other.batch(nrt); // the same number as x, in another group

    // A job of `finishedBatch` runs to completion first.
    KEEL_REQUIRE(group.submit(nrt, noting(shared, 5), JobPriority::Normal, finishedBatch).ok());
    KEEL_REQUIRE(becomesIdle(nrt, group));

    KEEL_REQUIRE(group.submit(nrt, gated(shared, 0), JobPriority::Normal, x).ok());
    KEEL_REQUIRE(eventually([&shared] { return shared->gate.waiting.load() == 1; }));
    KEEL_REQUIRE(group.submit(nrt, witnessed(shared, 10), JobPriority::Normal, x).ok());
    group.cancel(nrt, x);
    // Submitted to the same batch right after its cancel: it runs, and not cancelled.
    MoveOnlyJob afterCancel = [shared](JobContext& job) noexcept {
        shared->flagsSeen[1].store(job.cancelled() ? 1 : 0, std::memory_order_release);
        shared->log.note(11);
    };
    KEEL_REQUIRE(group.submit(nrt, std::move(afterCancel), JobPriority::Normal, x).ok());
    // Another group's batch, even with the same number, is not this group's.
    const Status wrongGroup = group.submit(nrt, noting(shared, 12), JobPriority::Normal, foreign);
    KEEL_REQUIRE(group.submit(nrt, witnessed(shared, 13), JobPriority::Normal, x).ok());
    group.cancel(nrt, foreign);
    // A batch whose jobs have all finished: cancelling it touches nothing that runs or waits now.
    KEEL_REQUIRE(group.submit(nrt, witnessed(shared, 14)).ok());
    group.cancel(nrt, finishedBatch);
    {
        // Destroying a JobBatch cancels nothing.
        const JobBatch temporary = group.batch(nrt);
        KEEL_REQUIRE(group.submit(nrt, witnessed(shared, 15), JobPriority::Normal, temporary).ok());
    }
    shared->gate.open();
    KEEL_REQUIRE(becomesIdle(nrt, group));
    printLog(shared->log);
    KEEL_CHECK_EQ(shared->flagsSeen[0].load(), 1); // running when x was cancelled
    KEEL_CHECK_EQ(shared->log.positionOf(10), -1); // pending when x was cancelled
    KEEL_CHECK(shared->log.positionOf(11) >= 0);
    KEEL_CHECK_EQ(shared->flagsSeen[1].load(), 0);
    KEEL_CHECK(wrongGroup.error().is(BaseError::InvalidArgument));
    KEEL_CHECK_EQ(shared->log.positionOf(12), -1);
    KEEL_CHECK(shared->log.positionOf(13) >= 0);
    KEEL_CHECK(shared->log.positionOf(14) >= 0);
    KEEL_CHECK(shared->log.positionOf(15) >= 0);
}

KEEL_TEST(jobs_refuse_to_wait_close_or_open_on_a_pool_thread) {
    const NonRealtime nrt;
    ReportRecorder reports;
    struct Outcome {
        std::atomic<bool> finished{false};
        bool waited = true;
        double waitMs = 0.0;
        Status closed{};
        double closeMs = 0.0;
        Status opened{};
    };
    auto outcome = std::make_shared<Outcome>();
    JobGroup keeper = openOrClosed(nrt); // so that a close allowed by mistake would not be the last
    JobGroup group = openOrClosed(nrt);
    KEEL_REQUIRE(keeper.isOpen() && group.isOpen());
    // Deliberately against rule 3: the job points at its own group, which the test keeps alive until
    // the job has finished. Each call would wait for this very job.
    JobGroup* self = &group;
    MoveOnlyJob asksForItself = [outcome, self](JobContext&) noexcept {
        const NonRealtime inside;
        uint64_t start = monotonicNanos();
        outcome->waited = self->waitIdle(inside, kLongWait);
        outcome->waitMs = elapsedMs(start);
        start = monotonicNanos();
        outcome->closed = self->closeWith(inside, kLongWait);
        outcome->closeMs = elapsedMs(start);
        outcome->opened = JobGroup::open(inside).status();
        outcome->finished.store(true, std::memory_order_release);
    };
    KEEL_REQUIRE(group.submit(nrt, std::move(asksForItself)).ok());
    // Long enough for both calls to run to their deadlines, as they would if the pool did not refuse
    // them, so that a failure below names the call that was not refused.
    KEEL_REQUIRE(eventually([&outcome] { return outcome->finished.load(std::memory_order_acquire); },
                            3 * kNoSchedulerDelayReachesMs));
    std::printf("    on a pool thread: waitIdle refused after %.2f ms, closeWith after %.2f ms\n",
                outcome->waitMs, outcome->closeMs);
    KEEL_CHECK_FALSE(outcome->waited);
    // Refused at once; a wait would have run to its deadline. Both are timed on the job's own thread,
    // which a loaded machine can preempt between the two clock reads, so the deadline is out of a
    // scheduler's reach and the bound is half of it.
    KEEL_CHECK(outcome->waitMs < kNoSchedulerDelayReachesMs / 2.0);
    KEEL_CHECK(outcome->closed.error().is(BaseError::WrongThread));
    KEEL_CHECK(outcome->closeMs < kNoSchedulerDelayReachesMs / 2.0);
    KEEL_CHECK(outcome->opened.error().is(BaseError::WrongThread));
    // Nothing deadlocked and the group is still open and working.
    KEEL_CHECK(group.isOpen());
    auto ranAfter = std::make_shared<std::atomic<bool>>(false);
    KEEL_CHECK(group.submit(nrt, [ranAfter](JobContext&) noexcept { ranAfter->store(true); }).ok());
    KEEL_CHECK(becomesIdle(nrt, group));
    KEEL_CHECK(ranAfter->load());
    const uint32_t expected = KEEL_CHECKS_ENABLED ? 1u : 0u;
    KEEL_CHECK_EQ(reports.reportsContaining("waitIdle on a pool thread"), expected);
    KEEL_CHECK_EQ(reports.reportsContaining("closeWith on a pool thread"), expected);
    KEEL_CHECK_EQ(reports.reportsContaining("open on a pool thread"), expected);
}

KEEL_TEST(jobs_start_with_the_floating_point_state_their_thread_started_with) {
#if !KEEL_ARCH_X64
    KEEL_SKIP("MXCSR is x86-64; the FPCR path has not run on an ARM64 machine");
#else
    const NonRealtime nrt;
    ReportRecorder reports;
    PoolSetup setup(nrt, oneThread()); // one thread, so every job below runs on the same one
    KEEL_REQUIRE(setup.ok());
    struct Seen {
        std::atomic<uint32_t> atStart[3] = {};
    };
    auto seen = std::make_shared<Seen>();
    constexpr uint32_t kFlushBits = 0x8040;    // flush-to-zero and denormals-are-zero
    constexpr uint32_t kTowardZero = 0x6000;   // rounding toward zero
    constexpr uint32_t kControlBits = 0xFFC0;  // MXCSR's control bits; 0..5 are sticky flags
    JobGroup group = openOrClosed(nrt);
    KEEL_REQUIRE(group.isOpen());
    // The first job changes the mode and leaves it changed, as a render without its own
    // DenormalGuard would.
    MoveOnlyJob careless = [seen](JobContext&) noexcept {
        const uint32_t mode = _mm_getcsr();
        seen->atStart[0].store(mode, std::memory_order_release);
        _mm_setcsr(mode | kFlushBits | kTowardZero);
    };
    // The second changes it and puts it back: that is its own business and is not reported.
    MoveOnlyJob careful = [seen](JobContext&) noexcept {
        const uint32_t mode = _mm_getcsr();
        seen->atStart[1].store(mode, std::memory_order_release);
        _mm_setcsr(mode | kFlushBits);
        _mm_setcsr(mode);
    };
    MoveOnlyJob reader = [seen](JobContext&) noexcept { seen->atStart[2].store(_mm_getcsr()); };
    KEEL_REQUIRE(group.submit(nrt, std::move(careless)).ok());
    KEEL_REQUIRE(group.submit(nrt, std::move(careful)).ok());
    KEEL_REQUIRE(group.submit(nrt, std::move(reader)).ok());
    KEEL_REQUIRE(becomesIdle(nrt, group));
    const uint32_t first = seen->atStart[0].load();
    const uint32_t second = seen->atStart[1].load();
    const uint32_t third = seen->atStart[2].load();
    std::printf("    MXCSR at the start of each job: 0x%04X 0x%04X 0x%04X\n", first, second, third);
    KEEL_CHECK_EQ(first & kFlushBits, 0u); // a new thread starts without them (0x1F80 on Windows)
    KEEL_CHECK_EQ(second & kControlBits, first & kControlBits);
    KEEL_CHECK_EQ(third & kControlBits, first & kControlBits);
    KEEL_CHECK_EQ(reports.reportsContaining("floating-point control state"), KEEL_CHECKS_ENABLED ? 1u : 0u);
    KEEL_CHECK_EQ(reports.reports(), KEEL_CHECKS_ENABLED ? 1u : 0u);
#endif
}

KEEL_TEST(jobs_close_a_realtime_scope_they_open_before_they_return) {
    const NonRealtime nrt;
    ReportRecorder reports;
    // The RT guard records instead of aborting, so a thread left realtime shows as counted
    // violations (the pool's own lock, taken on it) rather than as a dead test.
    struct GuardRecording {
        GuardRecording() noexcept {
            guard::clearViolations();
            guard::resetCounters();
            guard::setHandler(&guard::recordAndContinue);
        }
        ~GuardRecording() noexcept {
            guard::setHandler(nullptr);
            guard::clearViolations();
            guard::resetCounters();
        }
    } recording;
    PoolSetup setup(nrt, oneThread());
    KEEL_REQUIRE(setup.ok());
    struct Seen {
        std::atomic<int> insideScope{-1};  // the first job: registered while its scope was open
        std::atomic<int> laterRealtime{-1}; // the third: whether its thread was still registered
    };
    auto seen = std::make_shared<Seen>();
    JobGroup group = openOrClosed(nrt);
    KEEL_REQUIRE(group.isOpen());
    // An offline render inside a realtime scope, closed before the job returns: allowed (rule 1).
    // rt::RealtimeScope registers the thread through this registry, which is all base can see.
    MoveOnlyJob closesItsScope = [seen](JobContext&) noexcept {
        const int32_t slot = rtreg::registerCurrentThread();
        seen->insideScope.store(rtreg::isCurrentThreadRealtime() ? 1 : 0);
        rtreg::unregisterSlot(slot);
    };
    MoveOnlyJob leavesItOpen = [](JobContext&) noexcept {
        static_cast<void>(rtreg::registerCurrentThread());
    };
    // The next job on the same thread must find an ordinary Worker thread again.
    MoveOnlyJob comesAfter = [seen](JobContext&) noexcept {
        seen->laterRealtime.store(rtreg::isCurrentThreadRealtime() ? 1 : 0);
        const NonRealtime token; // a precondition report if the thread were still registered
        static_cast<void>(token);
    };
    KEEL_REQUIRE(group.submit(nrt, std::move(closesItsScope)).ok());
    KEEL_REQUIRE(becomesIdle(nrt, group));
    const uint32_t reportsAfterClosedScope = reports.reports();
    KEEL_REQUIRE(group.submit(nrt, std::move(leavesItOpen)).ok());
    KEEL_REQUIRE(group.submit(nrt, std::move(comesAfter)).ok());
    KEEL_REQUIRE(becomesIdle(nrt, group));
    const uint32_t expected = KEEL_CHECKS_ENABLED ? 1u : 0u;
    KEEL_CHECK_EQ(seen->insideScope.load(), 1);
    KEEL_CHECK_EQ(reportsAfterClosedScope, 0u);
    KEEL_CHECK_EQ(seen->laterRealtime.load(), 0);
    KEEL_CHECK_EQ(reports.reportsContaining("still registered as realtime"), expected);
    KEEL_CHECK_EQ(reports.reportsContaining("isCurrentThreadRealtime"), 0u); // the token's check never fired
    KEEL_CHECK_EQ(guard::totalViolations(), uint64_t{0}); // nothing ran as realtime after the job
}

KEEL_TEST(jobs_submit_on_a_realtime_thread_is_refused_and_reported_by_the_rt_guard) {
    const NonRealtime nrt; // made before the thread turns realtime, as a caller that kept one would
    JobGroup group = openOrClosed(nrt);
    KEEL_REQUIRE(group.isOpen());
    auto ran = std::make_shared<std::atomic<bool>>(false);
    MoveOnlyJob job = [ran](JobContext&) noexcept { ran->store(true); }; // built here: no allocation below
    guard::clearViolations();
    guard::resetCounters();
    guard::setHandler(&guard::recordAndContinue);
    const int32_t slot = rtreg::registerCurrentThread();
    const Status status = group.submit(nrt, std::move(job));
    rtreg::unregisterSlot(slot);
    const uint64_t blocking = guard::violationCount(guard::Violation::Blocking);
    const uint64_t locks = guard::violationCount(guard::Violation::Lock);
    guard::setHandler(nullptr);
    guard::clearViolations();
    guard::resetCounters();
    KEEL_REQUIRE(slot >= 0);
    KEEL_CHECK(status.error().is(BaseError::WrongThread));
    KEEL_CHECK_EQ(blocking, uint64_t{1}); // reported as the blocking call it would have been
    KEEL_CHECK_EQ(locks, uint64_t{0});    // refused before the pool's lock
    KEEL_CHECK(becomesIdle(nrt, group));
    KEEL_CHECK_FALSE(ran->load());
}

// A waiter is woken by the end of the job it waits for, not by its own deadline. This is the only
// test that asks. A wait that reaches its deadline still finds the job done, so a pool whose
// finishing job woke nobody passes every other wait (the framework session's fault injection,
// 2026-09-25: the suite ran for over ten minutes and failed nothing). Those waits now go through
// becomesIdle(), whose short slices make such a pool cost them a tenth of a second each; with the
// ten-second waits they had until 2026-10-14, the suite ran into ctest's 300 s limit before it
// reached this test, and a gate would have reported a timeout and named nothing.
//
// The deadline is out of a scheduler's reach (2026-10-02). The pool's threads run below normal
// priority, so whatever fills the processors at normal priority holds them off: during a gate this
// 30 ms job took 2.4 s, past the 2 s this test then allowed. Given a minute, a waiter the job wakes
// returns long before half of it, however busy the machine is; one only its deadline wakes returns
// at the minute.
KEEL_TEST(jobs_a_waiter_is_woken_when_the_job_ends_not_at_its_deadline) {
    constexpr Milliseconds kOutOfReach{kNoSchedulerDelayReachesMs};
    const NonRealtime nrt;
    JobGroup other = openOrClosed(nrt); // open, so that the close below is not the last one, which joins
    JobGroup group = openOrClosed(nrt);
    KEEL_REQUIRE(other.isOpen() && group.isOpen());
    const auto shortJob = [](JobContext&) noexcept {
        const NonRealtime inside;
        sleepMillis(inside, 30);
    };
    KEEL_REQUIRE(group.submit(nrt, shortJob).ok());
    uint64_t start = monotonicNanos();
    KEEL_REQUIRE(group.waitIdle(nrt, kOutOfReach));
    const double idleAfter = elapsedMs(start);
    // The close has to find the job running: a job still queued is dropped, and there is then nothing
    // to wait for (a first version of this check closed at once, 0.0 ms, and so tested nothing).
    auto started = std::make_shared<std::atomic<bool>>(false);
    KEEL_REQUIRE(group.submit(nrt, [started](JobContext&) noexcept {
                          started->store(true, std::memory_order_release);
                          const NonRealtime inside;
                          sleepMillis(inside, 30);
                      }).ok());
    KEEL_REQUIRE(eventually([&started] { return started->load(std::memory_order_acquire); }, kOutOfReach.count));
    start = monotonicNanos();
    const Status closed = group.closeWith(nrt, kOutOfReach);
    const double closedAfter = elapsedMs(start);
    std::printf("    a 30 ms job: waitIdle returned after %.1f ms, a close that is not the last after %.1f ms "
                "(both given %u ms)\n",
                idleAfter, closedAfter, kOutOfReach.count);
    KEEL_CHECK(closed.ok());
    // Half the deadline: no starvation a machine survives lasts that long, and a wait the job never
    // woke lasts the whole of it.
    KEEL_CHECK(idleAfter < 30000.0);
    KEEL_CHECK(closedAfter < 30000.0);
}
