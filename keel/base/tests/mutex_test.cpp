// base::Mutex is not recursive, and since 2026-10-05 it says so. A thread that locks it again while it holds it
// fails a check naming the mistake. Before, the standard mutex underneath threw out of a noexcept function on
// Windows - std::system_error and nothing else, which is how LODESTONE 0.3 crashed Live from an editor's onPoll
// under VST3's held Instance::controlMutex() (Codex, 2026-10-02) - and deadlocked silently elsewhere.

#include <keel/base/assert.hpp>
#include <keel/base/clock.hpp>
#include <keel/base/condition_variable.hpp>
#include <keel/base/mutex.hpp>
#include <keel/base/thread.hpp>
#include <keel/testing/test.hpp>

#include <atomic>
#include <cstdio>
#include <cstring>

using namespace keel::base;

namespace {

std::atomic<int> gReports{0};
std::atomic<const char*> gKind{nullptr};
std::atomic<const char*> gExpression{nullptr};
std::atomic<const char*> gFile{nullptr};

void recordingHandler(const char* kind, const char* expression, const char* file, int /*line*/) noexcept KEEL_RT {
    gReports.fetch_add(1, std::memory_order_relaxed);
    gKind.store(kind, std::memory_order_relaxed);
    gExpression.store(expression, std::memory_order_relaxed);
    gFile.store(file, std::memory_order_relaxed);
}

struct Recorder {
    Recorder() noexcept {
        gReports.store(0);
        gKind.store(nullptr);
        gExpression.store(nullptr);
        gFile.store(nullptr);
        setAssertHandler(&recordingHandler);
    }
    ~Recorder() noexcept { setAssertHandler(nullptr); }
    Recorder(const Recorder&) = delete;
    Recorder& operator=(const Recorder&) = delete;
};

struct Probe {
    Mutex* mutex = nullptr;
    std::atomic<bool> took{false};
    std::atomic<bool> heldThere{false};
};

void tryFromAnotherThread(void* context) noexcept {
    auto& probe = *static_cast<Probe*>(context);
    if (probe.mutex->tryLock()) {
        probe.heldThere.store(probe.mutex->heldByThisThread(), std::memory_order_relaxed);
        probe.took.store(true, std::memory_order_relaxed);
        probe.mutex->unlock();
    }
}

struct Waker {
    Mutex* mutex = nullptr;
    ConditionVariable* woken = nullptr;
    bool ready = false; ///< under the mutex
    std::atomic<bool> heldThere{false};
};

void wakeFromAnotherThread(void* context) noexcept {
    auto& waker = *static_cast<Waker*>(context);
    LockGuard lock(*waker.mutex); // the waiter has given it up, so this is no re-entry
    waker.heldThere.store(waker.mutex->heldByThisThread(), std::memory_order_relaxed);
    waker.ready = true;
    waker.woken->notifyOne();
}

} // namespace

KEEL_TEST(base_mutex_locked_again_by_the_thread_that_holds_it_says_so) {
    const NonRealtime nrt;
    Mutex mutex;
    {
        const Recorder recorder;
        LockGuard outer(mutex);
        KEEL_CHECK(mutex.heldByThisThread());
        KEEL_CHECK_FALSE(mutex.tryLock()); // a try is not a way past the rule, and reports nothing
        KEEL_CHECK_EQ(gReports.load(), 0);
        {
            LockGuard inner(mutex); // the mistake: an onPoll taking the lock VST3 already holds
            KEEL_CHECK_EQ(gReports.load(), 1);
        }
        KEEL_CHECK(mutex.heldByThisThread()); // the refused inner guard gave nothing back
        const char* kind = gKind.load();
        const char* expression = gExpression.load();
        KEEL_REQUIRE(kind != nullptr && expression != nullptr);
        KEEL_CHECK(std::strcmp(kind, "verification") == 0); // in every configuration
        KEEL_CHECK(std::strstr(expression, "locked again by the thread that holds it") != nullptr);
        KEEL_CHECK(std::strstr(expression, "controlMutex") != nullptr);
    }
    KEEL_CHECK_FALSE(mutex.heldByThisThread());

    // Released, another thread takes it, and holds it as itself.
    Probe probe;
    probe.mutex = &mutex;
    Thread other;
    KEEL_REQUIRE(other.start(nrt, "keel-mutex-probe", &tryFromAnotherThread, &probe).ok());
    other.join(nrt);
    KEEL_CHECK(probe.took.load());
    KEEL_CHECK(probe.heldThere.load());
    KEEL_CHECK_FALSE(mutex.heldByThisThread());
}

// A wait gives the mutex up and takes it back: nobody holds it meanwhile, and the waiter holds it again after,
// so a lock straight after the wait is a mistake again and a lock by another thread during it is not.
KEEL_TEST(base_mutex_is_its_waiters_again_after_a_condition_wait) {
    Mutex mutex;
    ConditionVariable never;
    LockGuard lock(mutex);
    KEEL_CHECK(mutex.heldByThisThread());
    KEEL_CHECK_FALSE(never.waitUntil(lock, monotonicNanos() + 2'000'000)); // 2 ms, and nobody notifies
    KEEL_CHECK(mutex.heldByThisThread());
    const Recorder recorder;
    mutex.lock();
    KEEL_CHECK_EQ(gReports.load(), 1);
    mutex.unlock(); // gives back the refused one only
    KEEL_CHECK(mutex.heldByThisThread());
}

// The untimed wait, ended by another thread that takes the mutex while the waiter has given it up: that thread
// holds it as itself, nothing is reported, and the waiter holds it again after.
KEEL_TEST(base_mutex_another_thread_takes_it_during_a_wait_and_the_waiter_gets_it_back) {
    const NonRealtime nrt;
    Mutex mutex;
    ConditionVariable woken;
    Waker waker;
    waker.mutex = &mutex;
    waker.woken = &woken;
    Thread other;
    bool heldAfter = false;
    int reports = -1;
    {
        const Recorder recorder;
        LockGuard lock(mutex);
        KEEL_REQUIRE(other.start(nrt, "keel-mutex-waker", &wakeFromAnotherThread, &waker).ok());
        while (!waker.ready) {
            woken.wait(lock);
        }
        heldAfter = mutex.heldByThisThread();
        reports = gReports.load();
    }
    other.join(nrt);
    KEEL_CHECK(waker.heldThere.load());
    KEEL_CHECK(heldAfter);
    KEEL_CHECK_EQ(reports, 0);
    KEEL_CHECK_FALSE(mutex.heldByThisThread());
}

// A check that stays on in every configuration names no machine path in a shipped one (docs/SDK.md): in Debug and
// Guarded it names its source file, elsewhere KEEL_CONTRACT_FILE's placeholder. On 2026-10-06 the re-entry check
// above passed __FILE__, and the SDK leg found the source tree's path in every product's Release binaries. Both
// the Guarded and the Release legs run this.
KEEL_TEST(base_a_check_that_stays_on_names_its_file_only_where_checks_are_on) {
    const Recorder recorder;
    KEEL_VERIFY(gReports.load() < 0); // false on purpose: the recording handler returns
    const char* verifyFile = gFile.load();
    Mutex mutex;
    const char* lockFile = nullptr;
    {
        LockGuard outer(mutex);
        LockGuard inner(mutex); // the re-entry, refused and reported
        lockFile = gFile.load();
    }
    KEEL_REQUIRE(verifyFile != nullptr && lockFile != nullptr);
#if KEEL_CHECKS_ENABLED
    std::printf("    checks on: KEEL_VERIFY names \"%s\", the re-entry \"%s\"\n", verifyFile, lockFile);
    KEEL_CHECK(std::strstr(verifyFile, "mutex_test.cpp") != nullptr);
    KEEL_CHECK(std::strstr(lockFile, "mutex.hpp") != nullptr);
#else
    std::printf("    checks off: KEEL_VERIFY names \"%s\", the re-entry \"%s\"\n", verifyFile, lockFile);
    const auto namesNoPath = [](const char* file) { return std::strpbrk(file, "/\\:") == nullptr; };
    KEEL_CHECK(namesNoPath(verifyFile));
    KEEL_CHECK(namesNoPath(lockFile));
#endif
    KEEL_CHECK_EQ(gReports.load(), 2);
}
