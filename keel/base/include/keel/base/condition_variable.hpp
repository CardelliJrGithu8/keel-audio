#pragma once

#include <keel/base/clock.hpp>
#include <keel/base/mutex.hpp>

#include <condition_variable>
#include <cstdint>

// A condition variable for non-realtime code, used with base::Mutex through a LockGuard: what a
// thread sleeps on until another thread has something for it, instead of polling with a sleep.
// The job pool's threads wait on one for work, and an owner waits on one for its jobs
// (docs/adr/0050-background-jobs.md).
//
// Waits are checked by the RT guard as Mutex::lock is: a realtime thread must never wait for
// another role (docs/REALTIME_SAFETY.md RS-2, RS-5), and one that does is reported as a blocking
// call. Notifying is not checked; realtime code wakes its workers through rt::wakeWorkers instead.
//
// Any wait may return without a notification (a spurious wake), so a caller tests its condition in
// a loop, or passes it to the forms that take one. Deadlines are absolute times on monotonicNanos(),
// so a loop of waits never stretches the time it was given. On Windows a timed wait sleeps in whole
// milliseconds at the scheduler's granularity (about 16 ms unless something raised the timer
// resolution), so it can return later than its deadline, never earlier.
//
// Threads: any non-realtime role; the calling thread holds the lock it passes.

namespace keel::base {

class ConditionVariable {
public:
    ConditionVariable() noexcept = default;
    ConditionVariable(const ConditionVariable&) = delete;
    ConditionVariable& operator=(const ConditionVariable&) = delete;

    /// Releases the lock's mutex, sleeps until notified (or woken spuriously) and holds the mutex
    /// again before it returns.
    void wait(LockGuard& lock) noexcept KEEL_BLOCKING;

    /// As wait(), but gives up at `deadlineNanos` (a monotonicNanos() time). False when it returned
    /// because the deadline had passed; true when woken before it, which says nothing about the
    /// caller's condition.
    [[nodiscard]] bool waitUntil(LockGuard& lock, uint64_t deadlineNanos) noexcept KEEL_BLOCKING;

    /// Sleeps until `done()` is true, testing it under the lock before every sleep.
    template <class Condition>
    void wait(LockGuard& lock, Condition done) noexcept {
        while (!done()) {
            wait(lock);
        }
    }

    /// Sleeps until `done()` is true or the deadline passes, and returns `done()` as last tested
    /// under the lock: true means the condition holds, whether or not the deadline passed as well.
    template <class Condition>
    [[nodiscard]] bool waitUntil(LockGuard& lock, uint64_t deadlineNanos, Condition done) noexcept {
        while (!done()) {
            if (!waitUntil(lock, deadlineNanos)) {
                return done();
            }
        }
        return true;
    }

    /// waitUntil() with the deadline `timeout` from now.
    template <class Condition>
    [[nodiscard]] bool waitFor(LockGuard& lock, Milliseconds timeout, Condition done) noexcept {
        return waitUntil(lock, monotonicNanos() + timeout.nanos(), done);
    }

    /// Wakes one waiting thread, if there is one.
    void notifyOne() noexcept;
    /// Wakes every waiting thread.
    void notifyAll() noexcept;

private:
    std::condition_variable condition_;
};

} // namespace keel::base
