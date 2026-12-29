// RT guard conformance (docs/REALTIME_SAFETY.md RS-8, ROADMAP M1 exit criteria).
// Injects an allocation, a blocking lock and a file open inside a realtime scope and expects each
// to be reported; the same operations outside the scope must be silent.

#include <keel/base/file.hpp>
#include <keel/base/memory.hpp>
#include <keel/base/mutex.hpp>
#include <keel/base/roles.hpp>
#include <keel/base/rt_guard.hpp>
#include <keel/base/rt_registry.hpp>
#include <keel/base/thread.hpp>
#include <keel/testing/test.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <new>
#include <shared_mutex>
#include <vector>

#if KEEL_OS_WINDOWS
#include <windows.h>
#endif

using namespace keel::base;

namespace {

constexpr std::size_t kKinds = static_cast<std::size_t>(guard::Violation::Count);
std::atomic<uint32_t> gReports[kKinds];

void recordingHandler(const guard::Report& report) noexcept KEEL_RT {
    gReports[static_cast<std::size_t>(report.kind)].fetch_add(1, std::memory_order_relaxed);
}

uint32_t reports(guard::Violation kind) noexcept {
    return gReports[static_cast<std::size_t>(kind)].load(std::memory_order_relaxed);
}

struct RecordingScope {
    RecordingScope() noexcept {
        for (auto& counter : gReports) {
            counter.store(0, std::memory_order_relaxed);
        }
        guard::resetCounters();
        guard::setHandler(&recordingHandler);
    }
    ~RecordingScope() noexcept { guard::setHandler(nullptr); }
};

struct RealtimeScope {
    int32_t slot;
    RealtimeScope() noexcept : slot(rtreg::registerCurrentThread()) {}
    ~RealtimeScope() noexcept { rtreg::unregisterSlot(slot); }
};

void heapTraffic() noexcept {
    // Direct calls to the allocation functions cannot be elided by the compiler.
    void* block = ::operator new(64);
    ::operator delete(block);
    std::vector<int> vector;
    vector.reserve(256);
}

void allocatingThreadEntry(void* /*context*/) noexcept { heapTraffic(); }

const char* kTempPath = "keel_rt_guard_conformance.tmp";

} // namespace

KEEL_TEST(guard_reports_allocation_inside_realtime_scope) {
    if (!guard::isCompiledIn()) {
        KEEL_SKIP("allocation interposition is compiled only in the Guarded configuration");
    }
    RecordingScope recording;
    int32_t slot = -1;
    {
        RealtimeScope realtime;
        slot = realtime.slot;
        heapTraffic();
    }
    KEEL_REQUIRE(slot >= 0);
    KEEL_CHECK(reports(guard::Violation::Allocation) >= 2u);
    KEEL_CHECK(reports(guard::Violation::Deallocation) >= 2u);
    KEEL_CHECK(guard::violationCount(guard::Violation::Allocation) >= 2u);
}

KEEL_TEST(guard_reports_lock_inside_realtime_scope) {
    if (!KEEL_CHECKS_ENABLED) {
        KEEL_SKIP("guard checks are compiled only in Debug and Guarded configurations");
    }
    RecordingScope recording;
    Mutex mutex;
    {
        RealtimeScope realtime;
        mutex.lock();
        mutex.unlock();
    }
    KEEL_CHECK_EQ(reports(guard::Violation::Lock), 1u);
}

KEEL_TEST(guard_reports_a_standard_or_operating_system_lock_inside_realtime_scope) {
    // The 2026-09-30 parameter-path review: the guard reported a lock only through keel::base::Mutex,
    // so a raw std::mutex in a realtime path - the one a product copies from an unreviewed draft into
    // an unannotated process() - passed every Guarded leg unreported (the review's probe: Lock 0 for
    // std::mutex, 1 for base::Mutex). Each lock and wait below, taken inside a realtime scope, must
    // be reported, once each; the trylocks and unlocks, which never wait, must not.
    if (!guard::isCompiledIn()) {
        KEEL_SKIP("the lock interposition is compiled only into Guarded executables");
    }
    if (!KEEL_OS_WINDOWS) {
        KEEL_SKIP("the lock interposition patches a Windows module's import table; elsewhere only base::Mutex reports");
    }
    RecordingScope recording;
    std::mutex plain;
    std::recursive_mutex recursive;
    std::shared_mutex shared;
    std::condition_variable condition;
    std::uint32_t expectedLocks = 0;
    std::uint32_t expectedWaits = 0;
    {
        RealtimeScope realtime;
        plain.lock();
        plain.unlock();
        { const std::lock_guard<std::mutex> held(plain); }
        recursive.lock();
        recursive.unlock();
        shared.lock();
        shared.unlock();
        shared.lock_shared();
        shared.unlock_shared();
        expectedLocks += 5;
        if (plain.try_lock()) {
            plain.unlock();
        }
        {
            std::unique_lock<std::mutex> held(plain); // a lock
            static_cast<void>(condition.wait_for(held, std::chrono::microseconds(1))); // a wait
        }
        expectedLocks += 1;
        expectedWaits += 1;
#if KEEL_OS_WINDOWS
        CRITICAL_SECTION section;
        InitializeCriticalSection(&section);
        EnterCriticalSection(&section);
        LeaveCriticalSection(&section);
        DeleteCriticalSection(&section);
        SRWLOCK srw = SRWLOCK_INIT;
        AcquireSRWLockExclusive(&srw);
        ReleaseSRWLockExclusive(&srw);
        AcquireSRWLockShared(&srw);
        ReleaseSRWLockShared(&srw);
        expectedLocks += 3;
        Sleep(0);
        static_cast<void>(WaitForSingleObject(GetCurrentProcess(), 0));
        expectedWaits += 2;
#endif
    }
    std::printf("    inside a realtime scope: %u locks reported (%u taken), %u blocking calls reported (%u made)\n",
                reports(guard::Violation::Lock), expectedLocks, reports(guard::Violation::Blocking), expectedWaits);
    KEEL_CHECK_EQ(reports(guard::Violation::Lock), expectedLocks);
    KEEL_CHECK_EQ(reports(guard::Violation::Blocking), expectedWaits);
}

KEEL_TEST(guard_reports_file_io_inside_realtime_scope) {
    if (!KEEL_CHECKS_ENABLED) {
        KEEL_SKIP("guard checks are compiled only in Debug and Guarded configurations");
    }
    RecordingScope recording;
    const NonRealtime nrt; // constructed before entering the realtime scope
    File file;
    Status opened;
    {
        RealtimeScope realtime;
        opened = file.open(nrt, kTempPath, File::Mode::Write);
        file.close();
    }
    KEEL_CHECK(opened.ok());
    KEEL_CHECK(reports(guard::Violation::FileIo) >= 1u);
    KEEL_CHECK(removeFile(nrt, kTempPath).ok());
}

KEEL_TEST(guard_is_silent_outside_realtime_scope) {
    RecordingScope recording;
    const NonRealtime nrt;
    heapTraffic();
    Mutex mutex;
    mutex.lock();
    mutex.unlock();
    File file;
    KEEL_CHECK(file.open(nrt, kTempPath, File::Mode::Write).ok());
    file.close();
    KEEL_CHECK(removeFile(nrt, kTempPath).ok());
    KEEL_CHECK_EQ(reports(guard::Violation::Allocation), 0u);
    KEEL_CHECK_EQ(reports(guard::Violation::Deallocation), 0u);
    KEEL_CHECK_EQ(reports(guard::Violation::Lock), 0u);
    KEEL_CHECK_EQ(reports(guard::Violation::FileIo), 0u);
}

KEEL_TEST(scoped_allow_suppresses_reports) {
    if (!guard::isCompiledIn()) {
        KEEL_SKIP("allocation interposition is compiled only in the Guarded configuration");
    }
    RecordingScope recording;
    {
        RealtimeScope realtime;
        guard::ScopedAllow allow;
        heapTraffic();
    }
    KEEL_CHECK_EQ(reports(guard::Violation::Allocation), 0u);
    KEEL_CHECK_EQ(reports(guard::Violation::Deallocation), 0u);
}

KEEL_TEST(guard_ignores_unregistered_threads) {
    if (!guard::isCompiledIn()) {
        KEEL_SKIP("allocation interposition is compiled only in the Guarded configuration");
    }
    RecordingScope recording;
    const NonRealtime nrt;
    Thread worker;
    {
        RealtimeScope realtime; // this thread is realtime; the worker is not
        KEEL_REQUIRE(worker.start(nrt, "keel-guard-worker", &allocatingThreadEntry, nullptr).ok());
        worker.join(nrt);
    }
    KEEL_CHECK_EQ(reports(guard::Violation::Allocation), 0u);
}

KEEL_TEST(realtime_registration_round_trip) {
    KEEL_CHECK(!rtreg::isCurrentThreadRealtime());
    const int32_t slot = rtreg::registerCurrentThread();
    KEEL_REQUIRE(slot >= 0);
    KEEL_CHECK(rtreg::isCurrentThreadRealtime());
    KEEL_CHECK_EQ(rtreg::registerCurrentThread(), slot); // idempotent
    rtreg::unregisterSlot(slot);
    KEEL_CHECK(!rtreg::isCurrentThreadRealtime());
}
