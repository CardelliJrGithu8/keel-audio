// A participant that arrives late for one job of a TaskSet, against begin() starting the next
// (2026-10-02: found by reading in the grain engine's review, reproduced here, fixed in task_set.cpp).
//
// begin() marks the transition (an odd job number) and then reads whether any participant is still
// inside; run() counts itself in and then reads the job number. Each side writes one variable and
// then reads the other's - the store-buffering shape - and release and acquire alone let both reads
// miss both writes: on x86 begin's store can wait in the core's store buffer while its load
// executes. begin then reads no participant while a participant that arrives late for the previous
// job reads the old job number, passes the job check and works inside the job begin is resetting:
// it claims the new job's tasks, possibly before the levels they depend on have run, runs them for
// a job it never entered, and a completion it counts can be lost to the reset.
//
// The audio thread here loops begin() and run() over a set of 16 levels of 2 tasks, with a context
// of its own for each job; a late participant reads set.job() and enters run() for that job, as a
// worker woken late for a dispatch would. Every task records whether its context belongs to the job
// its participant entered for and whether it started before the level before it had completed, and
// after each job the audio thread checks that every task ran exactly once in that job's context.
//
// Two things make the window easier to reach. The audio thread writes cache lines that miss every
// cache just before begin(), as an audio thread that has just written its output would, so the
// transition's store waits behind those writes while begin's load does not. And in the aimed test
// the late participant waits for the audio thread to announce its next begin() and enters just
// after, where the free test's participant enters whenever it reads an even job number.
//
// With release on the transition's store every run failed (MSVC Release, the i9-14900HX): a task of
// the next job ran for the late participant in 0.24 to 1.17 % of jobs when it entered freely with no
// lines written, 0.002 to 0.02 % when aimed with none, and 2.7 to 9.1 % with the 48 lines, almost
// always ahead of its level's dependencies. A lost completion (an abandoned job here) and a task run
// with the old function (a task run other than once in its own context) were never seen, but the
// memory model allows both. On x86 only that store's order can be shown failing: run()'s increment is
// a locked instruction, a full barrier whatever order it asks for (STATE.md, the TaskSet transition).
//
// The environment varies a run: KEEL_TEST_TRANSITION_MS its length (300 by default), _LINES the
// lines written before each begin() (48), _PAUSES the most spinPause()s a late participant waits
// before entering (8 free, 16 aimed) and _LATE the late participants (1, at most 3).

#include <keel/base/clock.hpp>
#include <keel/rt/scope.hpp>
#include <keel/rt/task_set.hpp>
#include <keel/rt/wake.hpp>
#include <keel/testing/test.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <thread>
#include <vector>

using namespace keel;
using namespace keel::rt;

namespace {

constexpr std::uint32_t kLevels = 16;
constexpr std::uint32_t kWidth = 2;
constexpr std::uint32_t kTasks = kLevels * kWidth;
constexpr std::uint32_t kRecords = 8; ///< a ring: consecutive jobs never share a context
constexpr std::uint32_t kMaxLate = 3; ///< late participants, worker indices 1 to 3

/// Results, not timing: neither side's deadline may be reached by a scheduler delay
/// (docs/TESTING.md, executor suites under load), so a job abandoned here is a lost completion.
constexpr std::uint64_t kNoSchedulerDelayReaches = 60'000'000'000;

/// What a run must have done before it may stop: a run the scheduler starved goes on past its time
/// until it has, for at most the grace, rather than passing on a handful of jobs or failing for want
/// of them.
constexpr std::uint64_t kMinJobs = 10'000;
constexpr std::uint64_t kMinEntries = 10'000;
constexpr std::uint64_t kGraceNanos = 30'000'000'000;

/// The memory the audio thread writes before each begin(): larger than the last-level cache, so a
/// line picked at random misses it.
constexpr std::uint32_t kPressureLineCount = 1u << 20; // 64 MiB
constexpr std::uint32_t kWordsPerLine = 8;

struct Transition;

/// One job's TaskFunction context: the job it was prepared for and what ran in it.
struct JobRecord {
    Transition* owner = nullptr;
    std::atomic<std::uint64_t> job{0};
    std::array<std::atomic<std::uint32_t>, kTasks> runs{};
    std::array<std::atomic<std::uint32_t>, kLevels> levelDone{};
    std::atomic<std::uint32_t> foreign{0};    ///< tasks run by a participant that entered run() for another job
    std::atomic<std::uint32_t> outOfOrder{0}; ///< tasks started before every task of the level before had run

    void prepare(std::uint64_t forJob) noexcept {
        job.store(forJob, std::memory_order_relaxed);
        for (std::atomic<std::uint32_t>& r : runs) {
            r.store(0, std::memory_order_relaxed);
        }
        for (std::atomic<std::uint32_t>& d : levelDone) {
            d.store(0, std::memory_order_relaxed);
        }
        foreign.store(0, std::memory_order_relaxed);
        outOfOrder.store(0, std::memory_order_relaxed);
    }
};

struct alignas(64) Counter {
    std::atomic<std::uint64_t> value{0};
};

struct Transition {
    std::array<std::atomic<std::uint64_t>, 1 + kMaxLate> entered{}; ///< the job each participant entered run() for
    std::array<JobRecord, kRecords> records{};
    std::array<Counter, 1 + kMaxLate> tasksBy{};
    Counter entries;                       ///< run() calls by the late participants
    alignas(64) std::atomic<std::uint64_t> ticket{0}; ///< raised by the audio thread just before each begin()
    alignas(64) std::atomic<bool> stop{false};
    volatile std::uint64_t* pressure = nullptr;
};

void runTask(void* context, std::uint32_t task, std::uint32_t worker, Realtime&) noexcept {
    auto* record = static_cast<JobRecord*>(context);
    Transition& t = *record->owner;
    const std::uint32_t level = task / kWidth;
    if (record->job.load(std::memory_order_relaxed) != t.entered[worker].load(std::memory_order_relaxed)) {
        record->foreign.fetch_add(1, std::memory_order_relaxed);
    }
    if (level > 0 && record->levelDone[level - 1].load(std::memory_order_acquire) < kWidth) {
        record->outOfOrder.fetch_add(1, std::memory_order_relaxed);
    }
    record->runs[task].fetch_add(1, std::memory_order_relaxed);
    t.tasksBy[worker].value.fetch_add(1, std::memory_order_relaxed);
    record->levelDone[level].fetch_add(1, std::memory_order_acq_rel);
}

struct Plan {
    const char* name = "";
    bool aimed = false;                 ///< the late participants enter just after each announced begin()
    std::uint32_t late = 1;             ///< late participants
    std::uint32_t pressureLines = 48;   ///< lines the audio thread writes just before begin()
    std::uint32_t maxDelayPauses = 16;  ///< a late participant waits up to this many spinPause()s before entering
    std::uint64_t nanos = 300'000'000;
};

struct Tally {
    std::uint64_t jobs = 0;
    std::uint64_t refused = 0;        ///< begin() found a participant that would not leave
    std::uint64_t foreignJobs = 0;    ///< a task ran for a participant that had entered another job
    std::uint64_t disorderedJobs = 0; ///< a task started before the level before it had completed
    std::uint64_t miscountedJobs = 0; ///< a task ran other than exactly once in its own job's context
    std::uint64_t abandonedJobs = 0;  ///< run() returned false: no deadline here is reachable but a lost completion's
};

/// The audio thread: begin() and run() back to back with a context of its own per job.
Tally runAudioThread(TaskSet& set, Transition& t, const Plan& plan, RealtimeThreadContext& context) noexcept {
    Tally tally;
    RealtimeScope scope(context);
    std::uint64_t lcg = 0x2545F4914F6CDD1Dull;
    std::uint64_t tickets = 0;
    const std::uint64_t start = base::monotonicNanos();
    for (;;) {
        const std::uint64_t elapsed = base::monotonicNanos() - start;
        const bool enough = tally.jobs >= kMinJobs && t.entries.value.load(std::memory_order_relaxed) >= kMinEntries;
        if ((elapsed >= plan.nanos && enough) || elapsed >= plan.nanos + kGraceNanos) {
            break;
        }
        const std::uint64_t next = (set.job() & ~std::uint64_t{1}) + 2; // what begin() publishes
        JobRecord& record = t.records[(next / 2) % kRecords];
        record.prepare(next);
        if (plan.aimed) {
            t.ticket.store(++tickets, std::memory_order_release);
        }
        for (std::uint32_t i = 0; i < plan.pressureLines; ++i) {
            lcg = lcg * 6364136223846793005ull + 1442695040888963407ull;
            const auto line = static_cast<std::uint32_t>(lcg >> 40) & (kPressureLineCount - 1);
            t.pressure[static_cast<std::size_t>(line) * kWordsPerLine] = next;
        }
        if (!set.begin(TaskFunction{&runTask, &record})) {
            ++tally.refused;
            continue;
        }
        t.entered[0].store(next, std::memory_order_relaxed);
        const bool completed = set.run(0, scope.token(), base::monotonicNanos() + kNoSchedulerDelayReaches, next);
        ++tally.jobs;
        bool miscounted = false;
        for (const std::atomic<std::uint32_t>& r : record.runs) {
            miscounted = miscounted || r.load(std::memory_order_relaxed) != 1;
        }
        tally.foreignJobs += record.foreign.load(std::memory_order_relaxed) != 0 ? 1u : 0u;
        tally.disorderedJobs += record.outOfOrder.load(std::memory_order_relaxed) != 0 ? 1u : 0u;
        tally.miscountedJobs += miscounted ? 1u : 0u;
        if (!completed) {
            ++tally.abandonedJobs;
            break; // it cost the whole deadline; one is enough to fail
        }
    }
    return tally;
}

/// A participant that reads the current job and enters run() for it, whenever it likes (free) or
/// just after the audio thread announces a begin() (aimed).
void lateParticipant(TaskSet& set, Transition& t, const Plan& plan, RealtimeThreadContext& context, std::uint32_t worker) noexcept {
    RealtimeScope scope(context);
    std::uint64_t seen = t.ticket.load(std::memory_order_acquire);
    std::uint32_t lcg = 0x9E3779B9u * worker;
    while (!t.stop.load(std::memory_order_relaxed)) {
        if (plan.aimed) {
            const std::uint64_t ticket = t.ticket.load(std::memory_order_acquire);
            if (ticket == seen) {
                continue; // no pause: enter the moment the announcement is visible
            }
            seen = ticket;
        }
        if (plan.maxDelayPauses != 0) {
            lcg = lcg * 1664525u + 1013904223u;
            for (std::uint32_t i = (lcg >> 16) % plan.maxDelayPauses; i > 0; --i) {
                spinPause();
            }
        }
        const std::uint64_t job = set.job();
        if ((job & 1) != 0) {
            continue; // a transition: no worker source hands one out
        }
        t.entered[worker].store(job, std::memory_order_relaxed);
        static_cast<void>(set.run(worker, scope.token(), base::monotonicNanos() + kNoSchedulerDelayReaches, job));
        t.entries.value.fetch_add(1, std::memory_order_relaxed);
    }
}

/// A number from the environment, or `fallback` when it is unset or not a number.
std::uint64_t envNumber(const char* name, std::uint64_t fallback) {
    const char* value = std::getenv(name);
    if (value == nullptr || value[0] < '0' || value[0] > '9') {
        return fallback;
    }
    return static_cast<std::uint64_t>(std::strtoull(value, nullptr, 10));
}

void runPlan(keel::testing::Context& ctx, Plan plan) {
    const base::NonRealtime nrt;
    plan.nanos = envNumber("KEEL_TEST_TRANSITION_MS", plan.nanos / 1'000'000u) * 1'000'000u;
    plan.pressureLines = static_cast<std::uint32_t>(envNumber("KEEL_TEST_TRANSITION_LINES", plan.pressureLines));
    plan.maxDelayPauses = static_cast<std::uint32_t>(envNumber("KEEL_TEST_TRANSITION_PAUSES", plan.maxDelayPauses));
    plan.late = static_cast<std::uint32_t>(envNumber("KEEL_TEST_TRANSITION_LATE", plan.late));
    KEEL_REQUIRE(plan.late >= 1 && plan.late <= kMaxLate);
    TaskSet set;
    std::vector<TaskEdge> edges;
    for (std::uint32_t level = 1; level < kLevels; ++level) {
        for (std::uint32_t from = 0; from < kWidth; ++from) {
            for (std::uint32_t to = 0; to < kWidth; ++to) {
                edges.push_back({(level - 1) * kWidth + from, level * kWidth + to});
            }
        }
    }
    KEEL_REQUIRE(set.configure(nrt, kTasks, edges).ok());
    KEEL_REQUIRE(set.levelCount() == kLevels);
    for (std::uint32_t task = 0; task < kTasks; ++task) {
        KEEL_REQUIRE(set.levelOf(task) == task / kWidth); // runTask's level arithmetic
    }
    std::vector<std::uint64_t> pressure(static_cast<std::size_t>(kPressureLineCount) * kWordsPerLine, 0); // touched here, outside the scopes
    auto transition = std::make_unique<Transition>();
    Transition& t = *transition;
    t.pressure = pressure.data();
    for (JobRecord& record : t.records) {
        record.owner = &t;
    }
    RealtimeThreadContext audio(nrt, RealtimeThreadContext::Config{});
    std::vector<std::unique_ptr<RealtimeThreadContext>> contexts;
    std::vector<std::thread> late;
    for (std::uint32_t i = 0; i < plan.late; ++i) {
        contexts.push_back(std::make_unique<RealtimeThreadContext>(nrt, RealtimeThreadContext::Config{}));
    }
    for (std::uint32_t i = 0; i < plan.late; ++i) {
        late.emplace_back([&set, &t, &plan, context = contexts[i].get(), worker = i + 1]() { lateParticipant(set, t, plan, *context, worker); });
    }
    const std::uint64_t started = base::monotonicNanos();
    const Tally tally = runAudioThread(set, t, plan, audio);
    const double ms = static_cast<double>(base::monotonicNanos() - started) / 1e6;
    t.stop.store(true, std::memory_order_relaxed);
    for (std::thread& thread : late) {
        thread.join();
    }
    std::uint64_t lateTasks = 0;
    for (std::uint32_t worker = 1; worker <= plan.late; ++worker) {
        lateTasks += t.tasksBy[worker].value.load(std::memory_order_relaxed);
    }
    const std::uint64_t entries = t.entries.value.load(std::memory_order_relaxed);
    std::printf("    %s (%u late, %u lines written before begin, up to %u pauses): %llu jobs in %.0f ms (%llu begins refused), %llu late "
                "entries ran %llu tasks; jobs in which a task ran for a participant of another job %llu, ran out of level order %llu, ran "
                "other than once in its own context %llu, abandoned %llu\n",
                plan.name, plan.late, plan.pressureLines, plan.maxDelayPauses, static_cast<unsigned long long>(tally.jobs), ms,
                static_cast<unsigned long long>(tally.refused), static_cast<unsigned long long>(entries),
                static_cast<unsigned long long>(lateTasks), static_cast<unsigned long long>(tally.foreignJobs),
                static_cast<unsigned long long>(tally.disorderedJobs), static_cast<unsigned long long>(tally.miscountedJobs),
                static_cast<unsigned long long>(tally.abandonedJobs));
    std::fflush(stdout);
    KEEL_CHECK(tally.jobs >= kMinJobs || tally.abandonedJobs != 0); // a run stops at its first abandoned job
    KEEL_CHECK(entries >= kMinEntries || tally.abandonedJobs != 0);
    KEEL_CHECK_EQ(tally.foreignJobs, std::uint64_t{0});
    KEEL_CHECK_EQ(tally.disorderedJobs, std::uint64_t{0});
    KEEL_CHECK_EQ(tally.miscountedJobs, std::uint64_t{0});
    KEEL_CHECK_EQ(tally.abandonedJobs, std::uint64_t{0});
    KEEL_CHECK(!set.referenced());
}

} // namespace

KEEL_TEST(taskset_a_late_participant_never_works_in_the_job_begin_is_starting_free) {
    Plan plan;
    plan.name = "free";
    plan.aimed = false;
    plan.maxDelayPauses = 8;
    runPlan(ctx, plan);
}

KEEL_TEST(taskset_a_late_participant_never_works_in_the_job_begin_is_starting_aimed) {
    Plan plan;
    plan.name = "aimed";
    plan.aimed = true;
    plan.maxDelayPauses = 16;
    runPlan(ctx, plan);
}
