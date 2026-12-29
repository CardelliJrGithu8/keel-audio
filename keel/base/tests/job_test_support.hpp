#pragma once

// Helpers shared by the job pool's tests (job_group_test.cpp, job_pool_test.cpp) and the condition
// variable's (condition_variable_test.cpp).
//
// Every wait here is bounded on the monotonic clock, so a broken pool fails a check instead of
// hanging the suite, and every timing claim a test makes is bounded by the time it measured, never
// by the sleep it asked for (docs/CLAUDE_ARCHITECT_BRIEF.md §11).
//
// Two kinds of wait, kept apart (docs/TESTING.md, "Job pool suites under load"):
// - A wait for the WORK - a job to start, a job to reach a gate, a group to go idle - fails only a
//   hang, never a loaded machine. A loaded machine can hold a pool thread off for seconds: on
//   2026-10-14 A Moment In Time's gate failed jobs_wait_idle_and_close_cover_every_running_job_of_
//   the_group at the 10 s these waits had then, whose two jobs gave each other 5 s to start.
// - A wait whose subject is the WAKE - that a waiter returns when its job ends rather than at its
//   deadline - belongs to jobs_a_waiter_is_woken_when_the_job_ends_not_at_its_deadline alone. A wait
//   that reaches its deadline still finds the job done, so no other wait can tell a pool whose
//   finishing job wakes nobody from a slow one. becomesIdle() waits in short slices, so such a pool
//   costs each of those waits a slice rather than its bound, and the suite reaches the test that
//   names the fault: with ten-second waits it timed out first (2026-10-14).

#include <keel/base/assert.hpp>
#include <keel/base/clock.hpp>
#include <keel/base/job_group.hpp>
#include <keel/base/job_pool.hpp>
#include <keel/base/thread.hpp>

#include <atomic>
#include <cstdint>
#include <cstring>

namespace keel::base::jobtest {

/// A bound no scheduler delay reaches, for a wait for the work: reaching it means a hang. The same
/// minute as the executor suites' rule (docs/TESTING.md, "Executor suites under load").
inline constexpr uint32_t kNoSchedulerDelayReachesMs = 60000;
/// How long becomesIdle() waits at a time before it looks again.
inline constexpr uint32_t kIdleSliceMs = 100;

/// Milliseconds on the monotonic clock since `startNanos`.
inline double elapsedMs(uint64_t startNanos) noexcept {
    return static_cast<double>(monotonicNanos() - startNanos) / 1.0e6;
}

/// Polls `done` every millisecond until it holds or `timeoutMs` passes; returns `done()`.
template <class Condition>
bool eventually(Condition done, uint32_t timeoutMs = kNoSchedulerDelayReachesMs) noexcept {
    const NonRealtime nrt;
    const uint64_t start = monotonicNanos();
    while (!done()) {
        if (elapsedMs(start) > static_cast<double>(timeoutMs)) {
            return done();
        }
        sleepMillis(nrt, 1);
    }
    return true;
}

/// Waits for `group` to have no pending and no running job; false only when the pool finished no job
/// at all for kNoSchedulerDelayReachesMs, which is a hang. Load may slow the group's jobs as much as
/// it likes: every job the pool finishes starts the minute again. It waits kIdleSliceMs at a time,
/// so a pool whose finishing job wakes nobody costs a slice, not the minute (the header above).
inline bool becomesIdle(const NonRealtime& nrt, JobGroup& group) noexcept {
    uint64_t finished = JobPool::snapshot(nrt).jobsRun;
    uint64_t progressAt = monotonicNanos();
    while (!group.waitIdle(nrt, Milliseconds{kIdleSliceMs})) {
        const uint64_t now = JobPool::snapshot(nrt).jobsRun;
        if (now != finished) {
            finished = now;
            progressAt = monotonicNanos();
        } else if (elapsedMs(progressAt) > static_cast<double>(kNoSchedulerDelayReachesMs)) {
            return group.waitIdle(nrt, Milliseconds{0});
        }
    }
    return true;
}

/// Holds jobs until it is opened. A job that passes it waits at most a bound no scheduler delay
/// reaches, so that a test which failed before opening it still ends.
struct Gate {
    std::atomic<bool> opened{false};
    std::atomic<uint32_t> waiting{0};

    void open() noexcept { opened.store(true, std::memory_order_release); }
    /// For a job: true once opened, false when the bound ran out first.
    bool pass(uint32_t timeoutMs = kNoSchedulerDelayReachesMs) noexcept {
        waiting.fetch_add(1, std::memory_order_acq_rel);
        return eventually([this] { return opened.load(std::memory_order_acquire); }, timeoutMs);
    }
};

/// The order in which jobs started, by label.
struct StartLog {
    static constexpr uint32_t kCapacity = 1024;
    std::atomic<uint32_t> count{0};
    int labels[kCapacity] = {};

    void note(int label) noexcept {
        const uint32_t at = count.fetch_add(1, std::memory_order_acq_rel);
        if (at < kCapacity) {
            labels[at] = label;
        }
    }
    [[nodiscard]] uint32_t size() const noexcept {
        const uint32_t n = count.load(std::memory_order_acquire);
        return n < kCapacity ? n : kCapacity;
    }
    /// The position of `label` in the log, or -1.
    [[nodiscard]] int positionOf(int label) const noexcept {
        for (uint32_t i = 0; i < size(); ++i) {
            if (labels[i] == label) {
                return static_cast<int>(i);
            }
        }
        return -1;
    }
};

/// Records the reports made through the assert handler while it lives, then puts the aborting
/// default back. The pool reports misuse with static text, so the pointers stay valid.
class ReportRecorder {
public:
    static constexpr uint32_t kCapacity = 16;

    ReportRecorder() noexcept {
        gCount.store(0, std::memory_order_relaxed);
        for (std::atomic<const char*>& text : gTexts) {
            text.store(nullptr, std::memory_order_relaxed);
        }
        setAssertHandler(&record);
    }
    ~ReportRecorder() noexcept { setAssertHandler(nullptr); }
    ReportRecorder(const ReportRecorder&) = delete;
    ReportRecorder& operator=(const ReportRecorder&) = delete;

    [[nodiscard]] uint32_t reports() const noexcept { return gCount.load(std::memory_order_acquire); }
    /// How many recorded reports contain `fragment`.
    [[nodiscard]] uint32_t reportsContaining(const char* fragment) const noexcept {
        uint32_t found = 0;
        for (const std::atomic<const char*>& text : gTexts) {
            const char* seen = text.load(std::memory_order_acquire);
            if (seen != nullptr && std::strstr(seen, fragment) != nullptr) {
                ++found;
            }
        }
        return found;
    }

private:
    // Writers: whichever thread reports, through the handler. Reader: the test, after the pool's
    // mutex (a waitIdle or a close) has ordered the report before it. Relaxed would do for the
    // count; acquire and release keep the text and the count together for a reader that polls.
    static void record(const char* /*kind*/, const char* expression, const char* /*file*/,
                       int /*line*/) noexcept KEEL_RT {
        const uint32_t at = gCount.fetch_add(1, std::memory_order_acq_rel);
        if (at < kCapacity) {
            gTexts[at].store(expression, std::memory_order_release);
        }
    }

    static inline std::atomic<uint32_t> gCount{0};
    static inline std::atomic<const char*> gTexts[kCapacity]{};
};

/// Configures the pool for one test and puts the defaults back when it goes. Declare it before the
/// test's groups, so that it outlives them: configure() is refused while a group is open.
class PoolSetup {
public:
    PoolSetup(const NonRealtime& nrt, const JobPoolOptions& options) noexcept
        : status_(JobPool::configure(nrt, options)) {}
    ~PoolSetup() noexcept {
        const NonRealtime nrt;
        static_cast<void>(JobPool::configure(nrt, {}));
    }
    PoolSetup(const PoolSetup&) = delete;
    PoolSetup& operator=(const PoolSetup&) = delete;

    [[nodiscard]] bool ok() const noexcept { return status_.ok(); }

private:
    Status status_;
};

} // namespace keel::base::jobtest
