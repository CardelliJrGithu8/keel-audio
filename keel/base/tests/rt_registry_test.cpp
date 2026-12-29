#include <keel/base/assert.hpp>
#include <keel/base/roles.hpp>
#include <keel/base/rt_guard.hpp>
#include <keel/base/rt_registry.hpp>
#include <keel/base/thread.hpp>
#include <keel/testing/test.hpp>

#include <atomic>

using namespace keel::base;

namespace {

std::atomic<int> gAssertions{0};

void recordingAssertHandler(const char* /*kind*/, const char* /*expression*/, const char* /*file*/,
                            int /*line*/) noexcept KEEL_RT {
    gAssertions.fetch_add(1, std::memory_order_relaxed);
}

struct AssertScope {
    AssertScope() noexcept {
        gAssertions.store(0);
        setAssertHandler(&recordingAssertHandler);
    }
    ~AssertScope() noexcept { setAssertHandler(nullptr); }
};

struct ProbeState {
    std::atomic<bool> observedRealtime{true};
};

void probeEntry(void* context) noexcept {
    auto* state = static_cast<ProbeState*>(context);
    state->observedRealtime.store(rtreg::isCurrentThreadRealtime(), std::memory_order_release);
}

} // namespace

KEEL_TEST(registry_tracks_only_registered_threads) {
    const NonRealtime nrt;
    const uint32_t before = rtreg::registeredCount();
    const int32_t slot = rtreg::registerCurrentThread();
    KEEL_REQUIRE(slot >= 0);
    KEEL_CHECK_EQ(rtreg::registeredCount(), before + 1u);
    KEEL_CHECK_EQ(rtreg::currentThreadSlot(), slot);

    ProbeState state;
    Thread probe;
    KEEL_REQUIRE(probe.start(nrt, "keel-probe", &probeEntry, &state).ok());
    {
        // The join is the test's scaffolding, a wait on a thread this test registered as realtime: the
        // guard sees it since it interposes the system's waits (2026-09-30), and would rightly report it.
        const guard::ScopedAllow scaffolding;
        probe.join(nrt);
    }
    KEEL_CHECK(!state.observedRealtime.load()); // another thread is not realtime

    rtreg::unregisterSlot(slot);
    KEEL_CHECK_EQ(rtreg::registeredCount(), before);
    KEEL_CHECK_EQ(rtreg::currentThreadSlot(), -1);
    rtreg::unregisterSlot(slot); // double unregister is harmless
    KEEL_CHECK_EQ(rtreg::registeredCount(), before);
}

KEEL_TEST(allowance_is_per_slot) {
    const int32_t slot = rtreg::registerCurrentThread();
    KEEL_REQUIRE(slot >= 0);
    KEEL_CHECK_EQ(rtreg::allowance(slot), 0);
    rtreg::adjustAllowance(slot, 2);
    KEEL_CHECK_EQ(rtreg::allowance(slot), 2);
    rtreg::adjustAllowance(slot, -2);
    KEEL_CHECK_EQ(rtreg::allowance(slot), 0);
    rtreg::unregisterSlot(slot);
    KEEL_CHECK_EQ(rtreg::allowance(-1), 0);
}

KEEL_TEST(non_realtime_token_asserts_on_realtime_thread) {
    if (!KEEL_CHECKS_ENABLED) {
        KEEL_SKIP("contract checks are disabled in this configuration");
    }
    AssertScope asserts;
    const int32_t slot = rtreg::registerCurrentThread();
    KEEL_REQUIRE(slot >= 0);
    {
        const NonRealtime token; // precondition violation, recorded by the handler
        static_cast<void>(token);
    }
    rtreg::unregisterSlot(slot);
    KEEL_CHECK_EQ(gAssertions.load(), 1);
    {
        const NonRealtime token; // fine outside the realtime scope
        static_cast<void>(token);
    }
    KEEL_CHECK_EQ(gAssertions.load(), 1);
}
