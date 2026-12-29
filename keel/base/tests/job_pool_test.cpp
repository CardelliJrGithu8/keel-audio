// The job pool's lifetime (docs/adr/0050-background-jobs.md, rules 2, 6 and 9; constraint 1): it
// starts with the first group and joins its threads at the last close, never grows with the number
// of groups, times out a close that is not the last, makes the last close wait for every running
// job, lets its threads retire when the last group is destroyed on one of them, and leaves no
// worker once every owner is gone - the shape of a plug-in DLL about to be unloaded.
//
// liveThreads counts workers inside their loop. A close that joined has also seen each thread end,
// because a join returns only once the thread has.

#include <keel/base/clock.hpp>
#include <keel/base/job_group.hpp>
#include <keel/base/job_pool.hpp>
#include <keel/base/thread.hpp>
#include <keel/testing/test.hpp>

#include "job_test_support.hpp"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <utility>
#include <vector>

#if KEEL_OS_WINDOWS
#include <windows.h>
#endif

using namespace keel::base;
using namespace keel::base::jobtest;

namespace {

/// For a close, which waits for running jobs and, the last one, for the threads: a bound no scheduler
/// delay reaches.
constexpr Milliseconds kLongWait{kNoSchedulerDelayReachesMs};

JobGroup openOrClosed(const NonRealtime& nrt, uint32_t maxConcurrent = 1,
                      Milliseconds closeDeadline = Milliseconds{2000}) noexcept {
    JobGroupOptions options;
    options.maxConcurrent = maxConcurrent;
    options.closeDeadline = closeDeadline;
    Result<JobGroup> opened = JobGroup::open(nrt, options);
    return opened.ok() ? std::move(opened).value() : JobGroup{};
}

/// A job that overruns: it ignores cancellation and holds its thread until released (or the hang guard).
struct Overrun {
    Gate release;
    std::atomic<uint32_t> started{0};
    std::atomic<uint32_t> finished{0};
};

MoveOnlyJob overrunning(const std::shared_ptr<Overrun>& overrun) noexcept {
    return [overrun](JobContext&) noexcept {
        overrun->started.fetch_add(1, std::memory_order_acq_rel);
        static_cast<void>(overrun->release.pass());
        overrun->finished.fetch_add(1, std::memory_order_acq_rel);
    };
}

/// Opens the gate after a delay, from a thread of its own, and records when it did.
struct DelayedRelease {
    std::shared_ptr<Overrun> overrun;
    uint32_t delayMs = 0;
    std::atomic<uint64_t> releasedAt{0};

    static void entry(void* context) noexcept {
        auto& self = *static_cast<DelayedRelease*>(context);
        const NonRealtime nrt;
        sleepMillis(nrt, self.delayMs);
        self.releasedAt.store(monotonicNanos(), std::memory_order_release);
        self.overrun->release.open();
    }
};

} // namespace

KEEL_TEST(job_pool_starts_at_the_first_open_and_joins_its_threads_at_the_last_close) {
    const NonRealtime nrt;
    PoolSetup setup(nrt, {});
    KEEL_REQUIRE(setup.ok());
    const JobPoolSnapshot idle = JobPool::snapshot(nrt);
    KEEL_REQUIRE_EQ(idle.openGroups, 0u);
    KEEL_CHECK_EQ(idle.liveThreads, 0u);
    const uint32_t threads = idle.threads;
    KEEL_CHECK_EQ(threads, hardwareThreadCount() < 2 ? hardwareThreadCount() : 2u); // the default
    {
        JobGroup first = openOrClosed(nrt);
        KEEL_REQUIRE(first.isOpen());
        KEEL_CHECK(eventually([&nrt, threads] { return JobPool::snapshot(nrt).liveThreads == threads; }));
        JobGroup second = openOrClosed(nrt);
        KEEL_REQUIRE(second.isOpen());
        const JobPoolSnapshot open = JobPool::snapshot(nrt);
        KEEL_CHECK_EQ(open.openGroups, 2u);
        KEEL_CHECK_EQ(open.starts, idle.starts + 1);                     // one start for both groups
        KEEL_CHECK_EQ(open.threadsStarted, idle.threadsStarted + threads);

        KEEL_CHECK(first.closeWith(nrt, kLongWait).ok());
        KEEL_CHECK_EQ(JobPool::snapshot(nrt).liveThreads, threads);        // not the last: threads stay
        KEEL_CHECK(second.closeWith(nrt, kLongWait).ok());
        const JobPoolSnapshot closed = JobPool::snapshot(nrt);             // read at once, no waiting
        KEEL_CHECK_EQ(closed.liveThreads, 0u);
        KEEL_CHECK_EQ(closed.openGroups, 0u);
        KEEL_CHECK_EQ(closed.drainingGroups, 0u);
    }
    // And again, cleanly, as a CLAP host's init after deinit would have it.
    JobGroup again = openOrClosed(nrt);
    KEEL_REQUIRE(again.isOpen());
    auto ran = std::make_shared<std::atomic<bool>>(false);
    KEEL_CHECK(again.submit(nrt, [ran](JobContext&) noexcept { ran->store(true); }).ok());
    KEEL_CHECK(becomesIdle(nrt, again));
    KEEL_CHECK(ran->load());
    KEEL_CHECK_EQ(JobPool::snapshot(nrt).starts, idle.starts + 2);
    KEEL_CHECK(again.closeWith(nrt, kLongWait).ok());
    const JobPoolSnapshot end = JobPool::snapshot(nrt);
    KEEL_CHECK_EQ(end.liveThreads, 0u);
    KEEL_CHECK_EQ(end.threadsStarted, idle.threadsStarted + 2 * threads);
}

KEEL_TEST(job_pool_threads_do_not_grow_with_the_number_of_groups) {
    const NonRealtime nrt;
    PoolSetup setup(nrt, {});
    KEEL_REQUIRE(setup.ok());
    const JobPoolSnapshot before = JobPool::snapshot(nrt);
    const uint32_t threads = before.threads;
    struct Samples {
        std::atomic<uint32_t> peakLive{0};
        std::atomic<uint32_t> ran{0};
    };
    auto samples = std::make_shared<Samples>();
    auto sampling = [&samples]() -> MoveOnlyJob {
        return [samples](JobContext&) noexcept {
            const NonRealtime inside;
            const uint32_t live = JobPool::snapshot(inside).liveThreads;
            uint32_t peak = samples->peakLive.load();
            while (live > peak && !samples->peakLive.compare_exchange_weak(peak, live)) {
            }
            samples->ran.fetch_add(1, std::memory_order_acq_rel);
        };
    };
    {
        // A hundred-instance session: 64 groups open at once, every one with work.
        std::vector<JobGroup> groups;
        for (int i = 0; i < 64; ++i) {
            groups.push_back(openOrClosed(nrt));
        }
        bool queued = true;
        for (JobGroup& group : groups) {
            queued = queued && group.isOpen() && group.submit(nrt, sampling()).ok();
        }
        KEEL_REQUIRE(queued);
        for (JobGroup& group : groups) {
            KEEL_CHECK(becomesIdle(nrt, group));
        }
        // Every thread of the start comes up (a quick flood can be over before the second has),
        // and no more: the count is the pool's, not the groups'.
        KEEL_CHECK(eventually([&nrt, threads] { return JobPool::snapshot(nrt).liveThreads == threads; }));
        KEEL_CHECK_EQ(JobPool::snapshot(nrt).openGroups, 64u);
    } // the vector closes them in order; the last one joins
    // Owners come and go: a hundred rounds of eight groups opened, used and closed.
    for (int round = 0; round < 100; ++round) {
        std::vector<JobGroup> groups;
        for (int i = 0; i < 8; ++i) {
            groups.push_back(openOrClosed(nrt));
            static_cast<void>(groups.back().submit(nrt, sampling()));
        }
        for (JobGroup& group : groups) {
            static_cast<void>(becomesIdle(nrt, group));
        }
    }
    const JobPoolSnapshot after = JobPool::snapshot(nrt);
    const uint64_t starts = after.starts - before.starts;
    std::printf("    %u threads; %llu starts; %llu threads started; peak %u live seen by a job; %u ran\n",
                threads, static_cast<unsigned long long>(starts),
                static_cast<unsigned long long>(after.threadsStarted - before.threadsStarted),
                samples->peakLive.load(), samples->ran.load());
    KEEL_CHECK(samples->peakLive.load() <= threads);
    KEEL_CHECK_EQ(after.threadsStarted - before.threadsStarted, starts * threads);
    KEEL_CHECK_EQ(starts, uint64_t{101}); // the 64 at once, then each round's own start
    KEEL_CHECK_EQ(after.liveThreads, 0u);
    KEEL_CHECK_EQ(after.openGroups, 0u);
    KEEL_CHECK_EQ(samples->ran.load(), 64u + 800u);
}

KEEL_TEST(job_pool_close_of_a_group_that_is_not_the_last_times_out_and_the_pool_finishes_its_job) {
    const NonRealtime nrt;
    PoolSetup setup(nrt, {});
    KEEL_REQUIRE(setup.ok());
    const JobPoolSnapshot before = JobPool::snapshot(nrt);
    auto overrun = std::make_shared<Overrun>();
    JobGroup keeper = openOrClosed(nrt);
    JobGroup group = openOrClosed(nrt);
    KEEL_REQUIRE(keeper.isOpen() && group.isOpen());
    KEEL_REQUIRE(group.submit(nrt, overrunning(overrun)).ok());
    KEEL_REQUIRE(eventually([&overrun] { return overrun->started.load() == 1; }));

    const uint64_t start = monotonicNanos();
    const Status closed = group.closeWith(nrt, Milliseconds{50});
    const double waitedMs = elapsedMs(start);
    const uint32_t finishedAtReturn = overrun->finished.load();
    const JobPoolSnapshot draining = JobPool::snapshot(nrt);
    std::printf("    the close waited %.1f ms for a job that overran its 50 ms deadline\n", waitedMs);
    KEEL_CHECK(closed.error().is(BaseError::Timeout));
    KEEL_CHECK(waitedMs >= 50.0);
    KEEL_CHECK_EQ(finishedAtReturn, 0u); // it returned without the job
    KEEL_CHECK_FALSE(group.isOpen());
    KEEL_CHECK(group.submit(nrt, overrunning(overrun)).error().is(BaseError::NotPrepared));
    KEEL_CHECK_EQ(draining.drainingGroups, 1u); // the pool keeps the closed group's state for its job
    KEEL_CHECK_EQ(draining.closeTimeouts, before.closeTimeouts + 1);

    overrun->release.open();
    KEEL_CHECK(eventually([&overrun] { return overrun->finished.load() == 1; }));
    // The closed group's state went with its job.
    KEEL_CHECK(eventually([&nrt] { return JobPool::snapshot(nrt).drainingGroups == 0; }));
    auto ran = std::make_shared<std::atomic<bool>>(false);
    KEEL_CHECK(keeper.submit(nrt, [ran](JobContext&) noexcept { ran->store(true); }).ok());
    KEEL_CHECK(becomesIdle(nrt, keeper));
    KEEL_CHECK(ran->load());
    KEEL_CHECK(keeper.closeWith(nrt, kLongWait).ok());
    KEEL_CHECK_EQ(JobPool::snapshot(nrt).liveThreads, 0u);
}

KEEL_TEST(job_pool_last_close_waits_for_every_running_job_and_leaves_no_thread) {
    const NonRealtime nrt;
    PoolSetup setup(nrt, {});
    KEEL_REQUIRE(setup.ok());
    if (JobPool::snapshot(nrt).threads < 2) {
        KEEL_SKIP("one hardware thread: two jobs cannot overrun at once");
    }
    auto overrun = std::make_shared<Overrun>();
    JobGroup first = openOrClosed(nrt);
    JobGroup last = openOrClosed(nrt);
    KEEL_REQUIRE(first.isOpen() && last.isOpen());
    KEEL_REQUIRE(first.submit(nrt, overrunning(overrun)).ok());
    KEEL_REQUIRE(last.submit(nrt, overrunning(overrun)).ok());
    KEEL_REQUIRE(eventually([&overrun] { return overrun->started.load() == 2; }));
    const Status firstClosed = first.closeWith(nrt, Milliseconds{20}); // not the last: leaves its job running

    DelayedRelease release;
    release.overrun = overrun;
    release.delayMs = 150;
    Thread releaser;
    KEEL_REQUIRE(releaser.start(nrt, "keel-jobs-release", &DelayedRelease::entry, &release).ok());
    const uint64_t start = monotonicNanos();
    const Status lastClosed = last.closeWith(nrt, Milliseconds{20});
    const uint64_t returnedAt = monotonicNanos();
    const uint32_t finishedAtReturn = overrun->finished.load();
    const JobPoolSnapshot after = JobPool::snapshot(nrt);
    releaser.join(nrt);
    const double releasedAt = static_cast<double>(release.releasedAt.load());
    const double afterRelease = (static_cast<double>(returnedAt) - releasedAt) / 1.0e6;
    std::printf("    the last close took %.1f ms and returned %.1f ms after the jobs were released\n",
                static_cast<double>(returnedAt - start) / 1.0e6, afterRelease);
    KEEL_CHECK(firstClosed.error().is(BaseError::Timeout));
    KEEL_CHECK(lastClosed.error().is(BaseError::Timeout)); // it outran its 20 ms, and says so
    KEEL_CHECK_EQ(finishedAtReturn, 2u);                    // both jobs, the earlier close's included
    KEEL_CHECK(afterRelease >= 0.0);
    KEEL_CHECK_EQ(after.liveThreads, 0u);
    KEEL_CHECK_EQ(after.openGroups, 0u);
    KEEL_CHECK_EQ(after.drainingGroups, 0u);
    KEEL_CHECK_EQ(after.runningJobs, 0u);
}

KEEL_TEST(job_pool_configure_is_refused_while_a_group_is_open_and_sets_threads_and_priority) {
    const NonRealtime nrt;
    struct Seen {
        std::atomic<int> priority{-99};
    };
    const auto readPriority = [](const std::shared_ptr<Seen>& seen) -> MoveOnlyJob {
        return [seen](JobContext&) noexcept {
#if KEEL_OS_WINDOWS
            seen->priority.store(GetThreadPriority(GetCurrentThread()), std::memory_order_release);
#else
            static_cast<void>(seen);
#endif
        };
    };
    {
        PoolSetup defaults(nrt, {});
        KEEL_REQUIRE(defaults.ok());
        JobGroup group = openOrClosed(nrt);
        KEEL_REQUIRE(group.isOpen());
        const uint32_t threads = JobPool::snapshot(nrt).threads;
        JobPoolOptions one;
        one.threads = 1;
        KEEL_CHECK(JobPool::configure(nrt, one).error().is(BaseError::Busy));
        KEEL_CHECK_EQ(JobPool::snapshot(nrt).threads, threads); // refused, so nothing changed
        auto seen = std::make_shared<Seen>();
        KEEL_REQUIRE(group.submit(nrt, readPriority(seen)).ok());
        KEEL_REQUIRE(becomesIdle(nrt, group));
#if KEEL_OS_WINDOWS
        KEEL_CHECK_EQ(seen->priority.load(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
    }
    {
        JobPoolOptions normal;
        normal.threads = 1;
        normal.belowNormal = false;
        PoolSetup setup(nrt, normal); // no group is open now
        KEEL_REQUIRE(setup.ok());
        JobGroup group = openOrClosed(nrt, 4);
        KEEL_REQUIRE(group.isOpen());
        KEEL_CHECK_EQ(JobPool::snapshot(nrt).threads, 1u);
        KEEL_CHECK_EQ(group.maxConcurrent(), 1u);
        auto seen = std::make_shared<Seen>();
        KEEL_REQUIRE(group.submit(nrt, readPriority(seen)).ok());
        KEEL_REQUIRE(becomesIdle(nrt, group));
#if KEEL_OS_WINDOWS
        KEEL_CHECK_EQ(seen->priority.load(), THREAD_PRIORITY_NORMAL);
#endif
    }
}

KEEL_TEST(job_pool_last_group_destroyed_on_a_pool_thread_lets_the_threads_retire) {
    const NonRealtime nrt;
    ReportRecorder reports;
    PoolSetup setup(nrt, {});
    KEEL_REQUIRE(setup.ok());
    const JobPoolSnapshot before = JobPool::snapshot(nrt);
    auto owner = std::make_unique<JobGroup>(openOrClosed(nrt));
    KEEL_REQUIRE(owner->isOpen());
    const uint32_t threads = before.threads;
    KEEL_REQUIRE(eventually([&nrt, threads] { return JobPool::snapshot(nrt).liveThreads == threads; }));
    JobGroup* group = owner.get();
    auto ran = std::make_shared<std::atomic<bool>>(false);
    // The job holds the only owner of its own group, as a job holding the last shared owner of an
    // editor would. Its captures are destroyed on the pool thread, and the group's destructor with them.
    MoveOnlyJob ownsItsGroup = [owned = std::move(owner), ran](JobContext&) noexcept { ran->store(true); };
    KEEL_REQUIRE(group->submit(nrt, std::move(ownsItsGroup)).ok());
    const bool retired = eventually([&nrt] {
        const JobPoolSnapshot now = JobPool::snapshot(nrt);
        return now.openGroups == 0 && now.liveThreads == 0;
    });
    const JobPoolSnapshot after = JobPool::snapshot(nrt);
    std::printf("    after the destructor ran on a pool thread: %u open groups, %u live threads, %llu start\n",
                after.openGroups, after.liveThreads,
                static_cast<unsigned long long>(after.starts - before.starts));
    KEEL_CHECK(ran->load());
    KEEL_CHECK(retired); // nobody joined them: they left once idle
    KEEL_CHECK_EQ(after.starts, before.starts + 1);
    KEEL_CHECK_EQ(reports.reportsContaining("destroyed on a pool thread"), KEEL_CHECKS_ENABLED ? 1u : 0u);

    // The next open joins the retired threads and starts afresh.
    JobGroup next = openOrClosed(nrt);
    KEEL_REQUIRE(next.isOpen());
    auto again = std::make_shared<std::atomic<bool>>(false);
    KEEL_CHECK(next.submit(nrt, [again](JobContext&) noexcept { again->store(true); }).ok());
    KEEL_CHECK(becomesIdle(nrt, next));
    KEEL_CHECK(again->load());
    KEEL_CHECK_EQ(JobPool::snapshot(nrt).starts, before.starts + 2);
    KEEL_CHECK(next.closeWith(nrt, kLongWait).ok());
    KEEL_CHECK_EQ(JobPool::snapshot(nrt).liveThreads, 0u);
}

KEEL_TEST(job_pool_unload_shape_leaves_no_worker_once_every_owner_is_gone) {
    const NonRealtime nrt;
    PoolSetup setup(nrt, {});
    KEEL_REQUIRE(setup.ok());
    const JobPoolSnapshot before = JobPool::snapshot(nrt);
    // What a plug-in instance or an editor would hold: its own state, shared with its jobs, and a group.
    struct Instance {
        std::shared_ptr<std::atomic<uint32_t>> work = std::make_shared<std::atomic<uint32_t>>(0);
        JobGroup jobs;
    };
    auto overrun = std::make_shared<Overrun>();
    std::vector<std::unique_ptr<Instance>> instances;
    for (int i = 0; i < 5; ++i) {
        auto instance = std::make_unique<Instance>();
        instance->jobs = openOrClosed(nrt, 1, Milliseconds{20});
        KEEL_REQUIRE(instance->jobs.isOpen());
        for (int j = 0; j < 4; ++j) {
            MoveOnlyJob counts = [work = instance->work](JobContext& job) noexcept {
                if (!job.cancelled()) {
                    work->fetch_add(1, std::memory_order_acq_rel);
                }
            };
            KEEL_REQUIRE(instance->jobs.submit(nrt, std::move(counts)).ok());
        }
        if (i == 2) {
            KEEL_REQUIRE(instance->jobs.submit(nrt, overrunning(overrun)).ok());
        }
        instances.push_back(std::move(instance));
    }
    KEEL_REQUIRE(eventually([&overrun] { return overrun->started.load() == 1; }));
    DelayedRelease release;
    release.overrun = overrun;
    release.delayMs = 100;
    Thread releaser;
    KEEL_REQUIRE(releaser.start(nrt, "keel-jobs-release", &DelayedRelease::entry, &release).ok());
    // The host destroys every instance, as it would before FreeLibrary. The third one's close times
    // out; the last one's waits for that job too, and joins.
    const uint64_t start = monotonicNanos();
    for (std::unique_ptr<Instance>& instance : instances) {
        instance.reset();
    }
    const uint64_t goneAt = monotonicNanos();
    const JobPoolSnapshot after = JobPool::snapshot(nrt);
    releaser.join(nrt);
    std::printf("    five owners gone in %.1f ms; %u live threads, %u running, %u draining, %llu timeouts\n",
                static_cast<double>(goneAt - start) / 1.0e6, after.liveThreads, after.runningJobs,
                after.drainingGroups,
                static_cast<unsigned long long>(after.closeTimeouts - before.closeTimeouts));
    KEEL_CHECK_EQ(after.liveThreads, 0u); // the main assertion: nothing left running this binary's code
    KEEL_CHECK_EQ(after.openGroups, 0u);
    KEEL_CHECK_EQ(after.drainingGroups, 0u);
    KEEL_CHECK_EQ(after.runningJobs, 0u);
    KEEL_CHECK_EQ(after.pendingJobs, 0u);
    KEEL_CHECK_EQ(overrun->finished.load(), 1u);
    KEEL_CHECK(goneAt >= release.releasedAt.load());
    KEEL_CHECK(after.closeTimeouts >= before.closeTimeouts + 1);
}

namespace {

/// Counts jobs as they are built, run and destroyed, so that each can be accounted for exactly once.
struct Ledger {
    std::atomic<uint32_t> built{0};
    std::atomic<uint32_t> ran{0};
    std::atomic<uint32_t> destroyedRun{0};
    std::atomic<uint32_t> destroyedUnrun{0};
    std::atomic<uint32_t> corrupt{0};
    std::atomic<uint32_t> openFailures{0};
};

struct Entry {
    std::shared_ptr<Ledger> ledger;
    bool invoked = false;

    explicit Entry(std::shared_ptr<Ledger> l) noexcept : ledger(std::move(l)) {
        ledger->built.fetch_add(1, std::memory_order_acq_rel);
    }
    Entry(Entry&& other) noexcept : ledger(std::move(other.ledger)), invoked(other.invoked) {}
    Entry& operator=(Entry&&) = delete;
    ~Entry() {
        if (ledger != nullptr) {
            (invoked ? ledger->destroyedRun : ledger->destroyedUnrun).fetch_add(1, std::memory_order_acq_rel);
        }
    }
};

/// One simulated owner on a thread of its own: opens a group, submits in two batches at both
/// priorities, cancels some of it or waits for it, and lets the destructor close it, over and over.
struct StressOwner {
    std::shared_ptr<Ledger> ledger;
    uint32_t rounds = 0;
    uint32_t seed = 1;

    static void entry(void* context) noexcept {
        auto& self = *static_cast<StressOwner*>(context);
        const NonRealtime nrt;
        uint32_t state = self.seed;
        for (uint32_t round = 0; round < self.rounds; ++round) {
            state = state * 1664525u + 1013904223u;
            JobGroup group = openOrClosed(nrt, 1 + ((state >> 30) & 1u), Milliseconds{2});
            if (!group.isOpen()) {
                self.ledger->openFailures.fetch_add(1, std::memory_order_acq_rel);
                continue;
            }
            const JobBatch a = group.batch(nrt);
            const JobBatch b = group.batch(nrt);
            for (int j = 0; j < 6; ++j) {
                MoveOnlyJob job = [entry = Entry(self.ledger)](JobContext& running) mutable noexcept {
                    entry.invoked = true;
                    entry.ledger->ran.fetch_add(1, std::memory_order_acq_rel);
                    volatile uint32_t spin = 0;
                    for (int k = 0; k < 2000 && !running.cancelled(); ++k) {
                        spin = spin + 1;
                    }
                };
                const JobPriority priority = j % 3 == 0 ? JobPriority::Background : JobPriority::Normal;
                static_cast<void>(group.submit(nrt, std::move(job), priority, j % 2 == 0 ? a : b));
            }
            switch ((state >> 16) & 3u) {
            case 0:
                group.cancel(nrt, a);
                break;
            case 1:
                group.cancelPending(nrt);
                break;
            case 2:
                static_cast<void>(group.waitIdle(nrt, Milliseconds{50}));
                break;
            default:
                break; // the destructor's close cancels whatever is left
            }
        }
    }
};

} // namespace

KEEL_TEST(job_pool_owners_destroyed_while_their_jobs_run_leave_the_jobs_what_they_own) {
    const NonRealtime nrt;
    JobPoolOptions four;
    four.threads = 4;
    PoolSetup setup(nrt, four);
    KEEL_REQUIRE(setup.ok());
    struct Owner {
        std::shared_ptr<std::vector<float>> payload; // destroyed after the group, which is declared later
        JobGroup jobs;
    };
    auto ledger = std::make_shared<Ledger>();
    JobGroup keeper = openOrClosed(nrt); // so that the owners' closes are not the last
    KEEL_REQUIRE(keeper.isOpen());
    std::vector<std::unique_ptr<Owner>> owners;
    for (int i = 0; i < 4; ++i) {
        auto owner = std::make_unique<Owner>();
        owner->payload = std::make_shared<std::vector<float>>(4096, static_cast<float>(i + 1));
        owner->jobs = openOrClosed(nrt, 2, Milliseconds{5});
        KEEL_REQUIRE(owner->jobs.isOpen());
        const double expected = 4096.0 * static_cast<double>(i + 1);
        for (int j = 0; j < 3; ++j) {
            // About 30 ms over what the job owns; like an overrun, it finishes its pass before it
            // would look at cancelled().
            MoveOnlyJob reads = [payload = owner->payload, entry = Entry(ledger),
                                 expected](JobContext&) mutable noexcept {
                entry.invoked = true;
                const uint64_t start = monotonicNanos();
                double sum = 0.0;
                do {
                    sum = 0.0;
                    for (const float value : *payload) {
                        sum += static_cast<double>(value);
                    }
                } while (elapsedMs(start) < 30.0);
                entry.ledger->corrupt.fetch_add(sum == expected ? 0u : 1u);
                entry.ledger->ran.fetch_add(1, std::memory_order_acq_rel);
            };
            KEEL_REQUIRE(owner->jobs.submit(nrt, std::move(reads)).ok());
        }
        owners.push_back(std::move(owner));
    }
    KEEL_REQUIRE(eventually([&nrt] { return JobPool::snapshot(nrt).runningJobs >= 2; }));
    owners.clear(); // every owner, its group and its own reference to the payload, while jobs run
    const JobPoolSnapshot atClear = JobPool::snapshot(nrt);
    KEEL_CHECK(eventually([&nrt] { return JobPool::snapshot(nrt).drainingGroups == 0; }));
    std::printf("    at the owners' destruction: %u jobs running, %u groups draining; %u of 12 ran, %u dropped\n",
                atClear.runningJobs, atClear.drainingGroups, ledger->ran.load(),
                ledger->destroyedUnrun.load());
    KEEL_CHECK_EQ(ledger->corrupt.load(), 0u);
    KEEL_CHECK(ledger->ran.load() >= 2u);
    KEEL_CHECK_EQ(ledger->destroyedRun.load(), ledger->ran.load());
    KEEL_CHECK_EQ(ledger->destroyedRun.load() + ledger->destroyedUnrun.load(), 12u);
    KEEL_CHECK(keeper.closeWith(nrt, kLongWait).ok());
    KEEL_CHECK_EQ(JobPool::snapshot(nrt).liveThreads, 0u);
}

KEEL_TEST(job_pool_stress_eight_owners_submit_cancel_and_close_at_once) {
    const NonRealtime nrt;
    PoolSetup setup(nrt, {});
    KEEL_REQUIRE(setup.ok());
    const JobPoolSnapshot before = JobPool::snapshot(nrt);
    auto ledger = std::make_shared<Ledger>();
    constexpr uint32_t kOwners = 8;
    constexpr uint32_t kRounds = 400;
    StressOwner owners[kOwners];
    Thread threads[kOwners];
    const uint64_t start = monotonicNanos();
    for (uint32_t i = 0; i < kOwners; ++i) {
        owners[i].ledger = ledger;
        owners[i].rounds = kRounds;
        owners[i].seed = 7919u * (i + 1);
        KEEL_REQUIRE(threads[i].start(nrt, "keel-jobs-owner", &StressOwner::entry, &owners[i]).ok());
    }
    for (Thread& thread : threads) {
        thread.join(nrt);
    }
    const JobPoolSnapshot after = JobPool::snapshot(nrt);
    std::printf("    %.0f ms: %u jobs built, %u ran, %u dropped; %llu pool starts, %llu close timeouts\n",
                elapsedMs(start), ledger->built.load(), ledger->ran.load(), ledger->destroyedUnrun.load(),
                static_cast<unsigned long long>(after.starts - before.starts),
                static_cast<unsigned long long>(after.closeTimeouts - before.closeTimeouts));
    KEEL_CHECK_EQ(ledger->openFailures.load(), 0u);
    KEEL_CHECK_EQ(ledger->built.load(), kOwners * kRounds * 6u);
    KEEL_CHECK_EQ(ledger->destroyedRun.load(), ledger->ran.load());
    KEEL_CHECK_EQ(ledger->destroyedRun.load() + ledger->destroyedUnrun.load(), ledger->built.load());
    // The owners' last close was the process's last close: it joined, and nothing is left.
    KEEL_CHECK_EQ(after.liveThreads, 0u);
    KEEL_CHECK_EQ(after.openGroups, 0u);
    KEEL_CHECK_EQ(after.drainingGroups, 0u);
    KEEL_CHECK_EQ(after.pendingJobs, 0u);
    KEEL_CHECK_EQ(after.runningJobs, 0u);
}
