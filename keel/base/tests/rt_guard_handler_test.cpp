// The handler a shipped bundle installs (docs/REALTIME_SAFETY.md RS-8). The default handler
// prints and aborts, which is right for a test binary and wrong for a plug-in: aborting takes the
// host down and every unsaved project in it. recordAndContinue keeps the first violation of each
// kind and returns, so the same mistake costs its author a defect report instead.

#include <keel/base/roles.hpp>
#include <keel/base/rt_guard.hpp>
#include <keel/base/rt_registry.hpp>
#include <keel/base/thread.hpp>
#include <keel/testing/test.hpp>

#include <atomic>
#include <cstdint>

using namespace keel::base;

namespace {

/// Installs recordAndContinue for the scope and puts the aborting default back afterwards, so a
/// later test that expects an abort still gets one.
struct RecordingBundle {
    RecordingBundle() noexcept {
        guard::clearViolations();
        guard::resetCounters();
        guard::setHandler(&guard::recordAndContinue);
    }
    ~RecordingBundle() noexcept {
        guard::setHandler(nullptr);
        guard::clearViolations();
        guard::resetCounters();
    }
};

struct RealtimeScope {
    int32_t slot;
    RealtimeScope() noexcept : slot(rtreg::registerCurrentThread()) {}
    ~RealtimeScope() noexcept { rtreg::unregisterSlot(slot); }
};

std::atomic<uint64_t> gWorkerThreadId{0};

/// A worker that pretends to be an audio thread and takes a lock on it.
void offendingThreadEntry(void* /*context*/) noexcept {
    RealtimeScope realtime;
    gWorkerThreadId.store(currentThreadId(), std::memory_order_release);
    guard::check(guard::Violation::Lock);
}

} // namespace

KEEL_TEST(guard_recording_handler_returns_instead_of_aborting) {
    RecordingBundle bundle;
    {
        RealtimeScope realtime;
        KEEL_REQUIRE(realtime.slot >= 0);
        // Reaching the next line at all is the property under test: with the default handler the
        // process would be gone by now.
        guard::check(guard::Violation::Lock);
        guard::check(guard::Violation::Lock);
        guard::check(guard::Violation::Lock);
        guard::check(guard::Violation::FileIo);
    }

    // The counters still count every violation, not only the first of each kind.
    KEEL_CHECK_EQ(guard::violationCount(guard::Violation::Lock), std::uint64_t{3});
    KEEL_CHECK_EQ(guard::violationCount(guard::Violation::FileIo), std::uint64_t{1});
    KEEL_CHECK(guard::totalViolations() >= 4u); // a Guarded build may also see an allocation

    guard::Report report{};
    KEEL_REQUIRE(guard::firstViolation(guard::Violation::Lock, report));
    KEEL_CHECK(report.kind == guard::Violation::Lock);
    KEEL_CHECK_EQ(report.threadId, static_cast<std::uint64_t>(currentThreadId()));

    KEEL_REQUIRE(guard::firstViolation(guard::Violation::FileIo, report));
    KEEL_CHECK(report.kind == guard::Violation::FileIo);

    // A kind that never happened has nothing to report, and the out parameter is left alone.
    guard::Report untouched{};
    untouched.kind = guard::Violation::Blocking;
    untouched.threadId = 0xABCDEF01u;
    KEEL_CHECK_FALSE(guard::firstViolation(guard::Violation::Blocking, untouched));
    KEEL_CHECK_EQ(untouched.threadId, std::uint64_t{0xABCDEF01u});
}

KEEL_TEST(guard_recording_handler_keeps_the_first_report_of_each_kind) {
    RecordingBundle bundle;
    const NonRealtime nrt;

    // The worker offends first, so its report is the one kept even though this thread offends
    // afterwards with the same kind.
    Thread worker;
    KEEL_REQUIRE(worker.start(nrt, "keel-guard-first", &offendingThreadEntry, nullptr).ok());
    worker.join(nrt);
    const std::uint64_t workerId = gWorkerThreadId.load(std::memory_order_acquire);
    KEEL_REQUIRE(workerId != 0);
    KEEL_REQUIRE(workerId != static_cast<std::uint64_t>(currentThreadId()));

    {
        RealtimeScope realtime;
        guard::check(guard::Violation::Lock);
    }
    guard::Report report{};
    KEEL_REQUIRE(guard::firstViolation(guard::Violation::Lock, report));
    KEEL_CHECK_EQ(report.threadId, workerId);
    KEEL_CHECK_EQ(guard::violationCount(guard::Violation::Lock), std::uint64_t{2});

    // Clearing forgets the reports without touching the counters, and the next violation claims
    // the slot again.
    guard::clearViolations();
    KEEL_CHECK_FALSE(guard::firstViolation(guard::Violation::Lock, report));
    KEEL_CHECK_EQ(guard::violationCount(guard::Violation::Lock), std::uint64_t{2});
    {
        RealtimeScope realtime;
        guard::check(guard::Violation::Lock);
    }
    KEEL_REQUIRE(guard::firstViolation(guard::Violation::Lock, report));
    KEEL_CHECK_EQ(report.threadId, static_cast<std::uint64_t>(currentThreadId()));
}

KEEL_TEST(guard_recording_handler_is_silent_off_the_realtime_threads) {
    RecordingBundle bundle;
    // A control thread is not registered, so nothing is reported however it behaves.
    guard::check(guard::Violation::Lock);
    guard::check(guard::Violation::Allocation);
    guard::Report report{};
    KEEL_CHECK_FALSE(guard::firstViolation(guard::Violation::Lock, report));
    KEEL_CHECK_EQ(guard::totalViolations(), std::uint64_t{0});
}
