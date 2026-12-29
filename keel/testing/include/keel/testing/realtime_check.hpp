#pragma once

#include <keel/base/rt_guard.hpp>
#include <keel/base/rt_registry.hpp>
#include <keel/testing/test.hpp>

#include <atomic>
#include <utility>

// Runs a callable under realtime rules and fails the test when the RT guard reports a violation.
// Allocation interposition exists only in the Guarded configuration; lock and file-I/O wrappers
// report in Debug and Guarded. Checks inside the callable must not fail (failure reporting
// allocates); make assertions on results after the call.
//
//   KEEL_CHECK_REALTIME_SAFE("SpscQueue push/pop", [&]() noexcept { ... });

namespace keel::testing {

namespace detail {

inline std::atomic<uint32_t> gRealtimeViolations{0};

inline void countViolation(const base::guard::Report& /*report*/) noexcept KEEL_RT {
    gRealtimeViolations.fetch_add(1, std::memory_order_relaxed);
}

} // namespace detail

/// RAII probe for tests: while alive, the calling thread is registered as realtime and every guard
/// report is counted silently instead of aborting. Scopes nest; the outermost one owns the
/// registration. Used by tests ported from Substrate in place of its RealtimeScope.
class RealtimeProbe {
public:
    RealtimeProbe() noexcept {
        if (base::rtreg::currentThreadSlot() < 0) {
            slot_ = base::rtreg::registerCurrentThread();
            owned_ = slot_ >= 0;
        }
        if (depth() == 0) {
            base::guard::setHandler(&detail::countViolation);
        }
        ++depth();
    }
    ~RealtimeProbe() noexcept {
        --depth();
        if (owned_) {
            base::rtreg::unregisterSlot(slot_);
        }
        if (depth() == 0) {
            base::guard::setHandler(nullptr);
        }
    }
    RealtimeProbe(const RealtimeProbe&) = delete;
    RealtimeProbe& operator=(const RealtimeProbe&) = delete;

    /// Violations counted since the last reset() (any probe).
    [[nodiscard]] static uint32_t violations() noexcept {
        return detail::gRealtimeViolations.load(std::memory_order_relaxed);
    }
    static void reset() noexcept { detail::gRealtimeViolations.store(0, std::memory_order_relaxed); }
    /// Whether the allocation interposition is compiled in (Guarded builds).
    [[nodiscard]] static bool allocationDetectionAvailable() noexcept { return base::guard::isCompiledIn(); }

private:
    static uint32_t& depth() noexcept {
        static uint32_t value = 0; // tests are single-threaded users of the probe
        return value;
    }

    int32_t slot_ = -1;
    bool owned_ = false;
};

template <class Fn>
void checkRealtimeSafe(Context& ctx, const char* what, Fn&& fn, const char* file, int line) {
    base::guard::setHandler(&detail::countViolation);
    detail::gRealtimeViolations.store(0, std::memory_order_relaxed);
    const int32_t slot = base::rtreg::registerCurrentThread();
    const bool owned = slot >= 0 && base::rtreg::currentThreadSlot() == slot;
    std::forward<Fn>(fn)();
    if (owned) {
        base::rtreg::unregisterSlot(slot);
    }
    base::guard::setHandler(nullptr);
    const uint32_t violations = detail::gRealtimeViolations.load(std::memory_order_relaxed);
    if (violations == 0) {
        ctx.pass();
    } else {
        ctx.fail(std::format("{}: {} realtime violation(s) reported by the RT guard", what, violations), file, line);
    }
}

} // namespace keel::testing

#define KEEL_CHECK_REALTIME_SAFE(what, fn) ::keel::testing::checkRealtimeSafe(ctx, (what), (fn), __FILE__, __LINE__)
