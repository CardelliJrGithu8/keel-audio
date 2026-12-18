// base::ConditionVariable: what a thread sleeps on until another thread has something for it -
// the wait primitive Spectral Scrambler asked for so that its workers stop polling
// (products/spectralscrambler/docs/KEEL_AUDIT.md §2.6), and what the job pool's threads sleep on.

#include <keel/base/clock.hpp>
#include <keel/base/condition_variable.hpp>
#include <keel/base/mutex.hpp>
#include <keel/base/rt_guard.hpp>
#include <keel/base/rt_registry.hpp>
#include <keel/base/thread.hpp>
#include <keel/testing/test.hpp>

#include "job_test_support.hpp"

#include <atomic>
#include <cstdint>
#include <cstdio>

using namespace keel::base;

namespace {

struct Mailbox {
    Mutex mutex;
    ConditionVariable changed;
    bool ready = false;  ///< guarded by mutex
    uint32_t tests = 0;  ///< how often the waiter tested its condition; guarded by mutex
    uint32_t delayMs = 0; ///< for the setter: how long to sleep before it sets `ready`
    // Written by one thread, read by the other after a join or an eventually().
    std::atomic<uint64_t> waitingSince{0};
    std::atomic<uint64_t> setAt{0};
};

void waiterEntry(void* context) noexcept {
    auto& box = *static_cast<Mailbox*>(context);
    LockGuard lock(box.mutex);
    box.changed.wait(lock, [&box] {
        ++box.tests;
        if (box.waitingSince.load(std::memory_order_relaxed) == 0) {
            box.waitingSince.store(monotonicNanos(), std::memory_order_release);
        }
        return box.ready;
    });
}

void setterEntry(void* context) noexcept {
    auto& box = *static_cast<Mailbox*>(context);
    const NonRealtime nrt;
    sleepMillis(nrt, box.delayMs);
    LockGuard lock(box.mutex);
    box.ready = true;
    box.setAt.store(monotonicNanos(), std::memory_order_release);
    box.changed.notifyAll();
}

} // namespace

KEEL_TEST(condition_variable_wakes_a_waiting_thread_without_polling) {
    const NonRealtime nrt;
    Mailbox box;
    Thread waiter;
    KEEL_REQUIRE(waiter.start(nrt, "keel-cv-waiter", &waiterEntry, &box).ok());
    KEEL_REQUIRE(jobtest::eventually([&box] { return box.waitingSince.load() != 0; }));
    sleepMillis(nrt, 100);
    uint64_t notifiedAt = 0;
    {
        LockGuard lock(box.mutex);
        box.ready = true;
        notifiedAt = monotonicNanos();
        box.changed.notifyOne();
    }
    waiter.join(nrt);
    const double sleptMs = static_cast<double>(notifiedAt - box.waitingSince.load()) / 1.0e6;
    std::printf("    the waiter slept %.1f ms (measured) and tested its condition %u times\n", sleptMs,
                box.tests);
    // The count means something only over a long enough sleep: a thread polling even at the
    // scheduler's 16 ms granularity would have tested it five times in 80 ms. A waiter that sleeps
    // tests it once before and once after the notification; a spurious wake may add one.
    KEEL_CHECK(sleptMs >= 80.0);
    KEEL_CHECK(box.tests <= 3u);
}

KEEL_TEST(condition_variable_timed_wait_gives_up_at_its_deadline_and_not_before) {
    const NonRealtime nrt;
    Mutex mutex;
    ConditionVariable never;
    const uint64_t start = monotonicNanos();
    bool held = true;
    {
        LockGuard lock(mutex);
        held = never.waitFor(lock, Milliseconds{30}, [] { return false; });
    }
    const double waitedMs = jobtest::elapsedMs(start);
    std::printf("    a 30 ms wait for a condition that never held returned after %.1f ms\n", waitedMs);
    KEEL_CHECK_FALSE(held);
    KEEL_CHECK(waitedMs >= 30.0);    // never before its deadline, on the deadline's own clock
    KEEL_CHECK(waitedMs < 10000.0);  // and it did give up

    {
        // A deadline already past returns false at once.
        LockGuard lock(mutex);
        KEEL_CHECK_FALSE(never.waitUntil(lock, monotonicNanos()));
    }

    // A condition that comes true before the deadline is seen, and the wait ends with it.
    Mailbox box;
    box.delayMs = 20;
    Thread setter;
    const uint64_t waitStart = monotonicNanos();
    KEEL_REQUIRE(setter.start(nrt, "keel-cv-setter", &setterEntry, &box).ok());
    bool seen = false;
    {
        LockGuard lock(box.mutex);
        seen = box.changed.waitFor(lock, Milliseconds{jobtest::kNoSchedulerDelayReachesMs},
                                   [&box] { return box.ready; });
    }
    const uint64_t returnedAt = monotonicNanos();
    setter.join(nrt);
    KEEL_CHECK(seen);
    KEEL_CHECK(returnedAt >= box.setAt.load());
    // Woken by the notification, not by the deadline: a wait it never reached lasts the whole minute,
    // and no scheduler delay lasts half of it.
    KEEL_CHECK(jobtest::elapsedMs(waitStart) < jobtest::kNoSchedulerDelayReachesMs / 2.0);
}

KEEL_TEST(condition_variable_wait_on_a_realtime_thread_is_reported_by_the_rt_guard) {
    guard::clearViolations();
    guard::resetCounters();
    guard::setHandler(&guard::recordAndContinue);
    Mutex mutex;
    ConditionVariable condition;
    const int32_t slot = rtreg::registerCurrentThread();
    {
        LockGuard lock(mutex); // a lock on a realtime thread: reported as one
        static_cast<void>(condition.waitUntil(lock, monotonicNanos())); // due already, but still a wait
    }
    rtreg::unregisterSlot(slot);
    const uint64_t blocking = guard::violationCount(guard::Violation::Blocking);
    const uint64_t locks = guard::violationCount(guard::Violation::Lock);
    {
        // The same off the realtime threads: nothing.
        LockGuard lock(mutex);
        static_cast<void>(condition.waitUntil(lock, monotonicNanos()));
    }
    const uint64_t blockingAfter = guard::violationCount(guard::Violation::Blocking);
    guard::setHandler(nullptr);
    guard::clearViolations();
    guard::resetCounters();
    KEEL_REQUIRE(slot >= 0);
    KEEL_CHECK_EQ(blocking, uint64_t{1});
    KEEL_CHECK_EQ(locks, uint64_t{1});
    KEEL_CHECK_EQ(blockingAfter, uint64_t{1});
}
