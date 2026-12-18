#pragma once

#include <keel/base/assert.hpp>
#include <keel/base/rt_guard.hpp>
#include <keel/base/thread.hpp>

#include <atomic>
#include <cstdint>
#include <mutex>

// Blocking mutex for non-realtime code. lock() is checked by the RT guard so that a realtime
// thread acquiring it is reported (RS-2, RS-8). Realtime code never uses this type (RS-4).
//
// Not recursive, and it says so: a thread that locks it again while it holds it fails a
// KEEL_VERIFY-style check naming the mistake, in every configuration, instead of what the standard
// mutex underneath does - an exception escaping a noexcept function on Windows, which terminates
// with nothing but `std::system_error` to go on, and a silent deadlock elsewhere. The usual way in
// is an editor's poll: in VST3 the adapter holds Instance::controlMutex() around Editor::poll and
// so around onPoll, and LODESTONE 0.3 took it again there and crashed Live (Codex, 2026-10-02).

namespace keel::base {

class ConditionVariable;

class Mutex {
public:
    Mutex() noexcept = default;
    Mutex(const Mutex&) = delete;
    Mutex& operator=(const Mutex&) = delete;

    void lock() noexcept KEEL_BLOCKING {
        guard::check(guard::Violation::Lock);
        const ThreadId self = currentThreadId();
        if (owner_.load(std::memory_order_relaxed) == self) {
            lockedAgain();
            // Reached only under a test's recording assert handler: the lock is not taken a second
            // time, and the matching unlock() gives nothing back.
            ++repeats_;
            return;
        }
        // Reported once, here, in every configuration: a Guarded Windows module also interposes the
        // standard mutex underneath (guard_new.cpp), which would report it a second time.
        const guard::ScopedAllow reported;
        mutex_.lock();
        owner_.store(self, std::memory_order_relaxed);
    }
    /// False when another thread holds the mutex, or this one does: a try is not a way past the rule.
    [[nodiscard]] bool tryLock() noexcept {
        const ThreadId self = currentThreadId();
        if (owner_.load(std::memory_order_relaxed) == self || !mutex_.try_lock()) {
            return false;
        }
        owner_.store(self, std::memory_order_relaxed);
        return true;
    }
    void unlock() noexcept {
        if (repeats_ > 0) {
            --repeats_;
            return;
        }
        owner_.store(0, std::memory_order_relaxed);
        mutex_.unlock();
    }
    /// Whether the calling thread holds the mutex: for a check of lock discipline, never for deciding
    /// whether to lock (that is the recursion this type refuses).
    [[nodiscard]] bool heldByThisThread() const noexcept {
        return owner_.load(std::memory_order_relaxed) == currentThreadId();
    }

private:
    friend class ConditionVariable; // waits release and retake the standard mutex underneath

    static void lockedAgain() noexcept {
        // KEEL_CONTRACT_FILE, never __FILE__: this check is on in every configuration and every product links
        // it, so a raw __FILE__ put the source tree's path into every shipped binary (the SDK leg, 2026-10-06).
        assertFailed("verification",
                     "a base::Mutex locked again by the thread that holds it (it is not recursive; in a VST3 "
                     "plug-in an editor's poll and onPoll already run under Instance::controlMutex())",
                     KEEL_CONTRACT_FILE, __LINE__);
    }

    std::mutex mutex_;
    /// The thread that holds it, 0 when none. Each thread only ever compares it with its own id, so
    /// relaxed is enough: a thread always sees its own last store.
    std::atomic<ThreadId> owner_{0};
    std::uint32_t repeats_ = 0; ///< refused re-entries a recording handler let return; the owner's alone
};

class LockGuard {
public:
    explicit LockGuard(Mutex& mutex) noexcept KEEL_BLOCKING : mutex_(mutex) { mutex_.lock(); }
    ~LockGuard() noexcept { mutex_.unlock(); }
    LockGuard(const LockGuard&) = delete;
    LockGuard& operator=(const LockGuard&) = delete;

private:
    friend class ConditionVariable;

    Mutex& mutex_;
};

} // namespace keel::base
