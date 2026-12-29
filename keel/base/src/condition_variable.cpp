#include <keel/base/condition_variable.hpp>

#include <keel/base/rt_guard.hpp>

#include <chrono>
#include <mutex>

namespace keel::base {

// The standard wait takes a unique_lock over the standard mutex inside base::Mutex. The LockGuard
// already owns that mutex, so the wait borrows it (adopt_lock) and gives it back still locked
// (release), and the LockGuard unlocks it once, as it would have without the wait. Re-taking the
// mutex inside the standard wait does not pass through Mutex::lock, so a realtime caller is reported
// once, as a blocking call, and not a second time as a lock. While the wait has given the mutex up,
// the Mutex says nobody holds it, and the waiter is its owner again once the wait has it back.

void ConditionVariable::wait(LockGuard& lock) noexcept KEEL_BLOCKING {
    guard::check(guard::Violation::Blocking);
    // Reported once, above: a Guarded Windows module also interposes the standard wait (guard_new.cpp).
    const guard::ScopedAllow reported;
    Mutex& mutex = lock.mutex_;
    const ThreadId self = mutex.owner_.load(std::memory_order_relaxed);
    std::unique_lock<std::mutex> borrowed(mutex.mutex_, std::adopt_lock);
    mutex.owner_.store(0, std::memory_order_relaxed);
    condition_.wait(borrowed);
    mutex.owner_.store(self, std::memory_order_relaxed);
    static_cast<void>(borrowed.release());
}

bool ConditionVariable::waitUntil(LockGuard& lock, uint64_t deadlineNanos) noexcept KEEL_BLOCKING {
    guard::check(guard::Violation::Blocking);
    const guard::ScopedAllow reported; // as in wait()
    const uint64_t now = monotonicNanos();
    if (now >= deadlineNanos) {
        return false;
    }
    Mutex& mutex = lock.mutex_;
    const ThreadId self = mutex.owner_.load(std::memory_order_relaxed);
    std::unique_lock<std::mutex> borrowed(mutex.mutex_, std::adopt_lock);
    const std::chrono::nanoseconds remaining(static_cast<int64_t>(deadlineNanos - now));
    mutex.owner_.store(0, std::memory_order_relaxed);
    static_cast<void>(condition_.wait_for(borrowed, remaining));
    mutex.owner_.store(self, std::memory_order_relaxed);
    static_cast<void>(borrowed.release());
    // Measured on the same clock as the deadline, not taken from the standard wait's status, whose
    // clock is its own.
    return monotonicNanos() < deadlineNanos;
}

void ConditionVariable::notifyOne() noexcept { condition_.notify_one(); }

void ConditionVariable::notifyAll() noexcept { condition_.notify_all(); }

} // namespace keel::base
