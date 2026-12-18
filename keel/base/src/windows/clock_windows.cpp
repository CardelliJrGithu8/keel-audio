#include <keel/base/clock.hpp>

#include <windows.h>

#include <intrin.h>

namespace keel::base {

namespace {

int64_t queryFrequency() noexcept {
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    return frequency.QuadPart;
}

const int64_t gFrequency = queryFrequency();

} // namespace

uint64_t monotonicNanos() noexcept KEEL_RT {
    LARGE_INTEGER counter;
    // QueryPerformanceCounter is a bounded user-mode read of the invariant TSC or the HPET.
    KEEL_RT_UNSAFE_BEGIN
    QueryPerformanceCounter(&counter);
    KEEL_RT_UNSAFE_END
    const uint64_t ticks = static_cast<uint64_t>(counter.QuadPart);
    const uint64_t frequency = static_cast<uint64_t>(gFrequency);
    // Split to avoid overflow: ticks * 1e9 can exceed 64 bits after a few hours at 10 MHz.
    const uint64_t seconds = ticks / frequency;
    const uint64_t remainder = ticks % frequency;
    return seconds * 1000000000ull + (remainder * 1000000000ull) / frequency;
}

uint64_t cycleCount() noexcept KEEL_RT {
    KEEL_RT_UNSAFE_BEGIN
#if KEEL_ARCH_X64
    return __rdtsc();
#else
    return static_cast<uint64_t>(_ReadStatusReg(ARM64_CNTVCT));
#endif
    KEEL_RT_UNSAFE_END
}

uint64_t threadCpuNanos() noexcept {
    FILETIME creation{};
    FILETIME exited{};
    FILETIME kernel{};
    FILETIME user{};
    KEEL_RT_UNSAFE_BEGIN
    const BOOL ok = GetThreadTimes(GetCurrentThread(), &creation, &exited, &kernel, &user);
    KEEL_RT_UNSAFE_END
    if (ok == FALSE) {
        return 0;
    }
    // Both are 100 ns units in a split 64-bit value. Kernel time counts: a thread blocked in the
    // scheduler is not running, and a thread doing syscalls is.
    const auto toNanos = [](const FILETIME& time) {
        const uint64_t ticks = (static_cast<uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
        return ticks * 100ull;
    };
    return toNanos(kernel) + toNanos(user);
}

CpuTime systemCpuTime() noexcept {
    FILETIME idle{};
    FILETIME kernel{};
    FILETIME user{};
    KEEL_RT_UNSAFE_BEGIN
    const BOOL ok = GetSystemTimes(&idle, &kernel, &user);
    KEEL_RT_UNSAFE_END
    if (ok == FALSE) {
        return {};
    }
    const auto toNanos = [](const FILETIME& time) {
        const uint64_t ticks = (static_cast<uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
        return ticks * 100ull;
    };
    // GetSystemTimes counts idle time inside the kernel figure, so the total is kernel + user and
    // the busy part is that minus idle.
    const uint64_t total = toNanos(kernel) + toNanos(user);
    const uint64_t idleNanos = toNanos(idle);
    return CpuTime{total > idleNanos ? total - idleNanos : 0ull, total};
}

double calibrateNanosPerCycle(const NonRealtime& /*nrt*/) noexcept {
    const uint64_t startNanos = monotonicNanos();
    const uint64_t startCycles = cycleCount();
    uint64_t nowNanos = startNanos;
    while (nowNanos - startNanos < 20000000ull) { // 20 ms
        nowNanos = monotonicNanos();
    }
    const uint64_t endCycles = cycleCount();
    const uint64_t cycles = endCycles - startCycles;
    if (cycles == 0) {
        return 0.0;
    }
    return static_cast<double>(nowNanos - startNanos) / static_cast<double>(cycles);
}

} // namespace keel::base
