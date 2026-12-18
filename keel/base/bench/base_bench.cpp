// Base benchmarks: clock reads, registry lookup and guard check overhead.

#include <keel/base/clock.hpp>
#include <keel/base/rt_guard.hpp>
#include <keel/base/rt_registry.hpp>
#include <keel/bench/bench.hpp>

using namespace keel;
using namespace keel::base;

KEEL_BENCH(base_monotonic_nanos) {
    state.setItems(1);
    state.measure([&]() noexcept { bench::doNotOptimize(monotonicNanos()); });
}

KEEL_BENCH(base_cycle_count) {
    state.setItems(1);
    state.measure([&]() noexcept { bench::doNotOptimize(cycleCount()); });
}

KEEL_BENCH(base_registry_lookup_unregistered) {
    state.setItems(1);
    state.measure([&]() noexcept { bench::doNotOptimize(rtreg::currentThreadSlot()); });
}

KEEL_BENCH(base_registry_lookup_registered) {
    const int32_t slot = rtreg::registerCurrentThread();
    state.setItems(1);
    state.measure([&]() noexcept { bench::doNotOptimize(rtreg::currentThreadSlot()); });
    rtreg::unregisterSlot(slot);
}

KEEL_BENCH(base_guard_check_off_realtime) {
    state.setItems(1);
    state.measure([&]() noexcept { guard::check(guard::Violation::Lock); });
}
