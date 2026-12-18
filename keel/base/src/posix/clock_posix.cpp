#include <keel/base/clock.hpp>

#include <time.h>

#if KEEL_ARCH_X64
#include <x86intrin.h>
#endif

namespace keel::base {

uint64_t monotonicNanos() noexcept KEEL_RT {
    timespec now{};
    // clock_gettime(CLOCK_MONOTONIC) is served from the vDSO / commpage without a system call.
    KEEL_RT_UNSAFE_BEGIN
    clock_gettime(CLOCK_MONOTONIC, &now);
    KEEL_RT_UNSAFE_END
    return static_cast<uint64_t>(now.tv_sec) * 1000000000ull + static_cast<uint64_t>(now.tv_nsec);
}

uint64_t cycleCount() noexcept KEEL_RT {
    KEEL_RT_UNSAFE_BEGIN
#if KEEL_ARCH_X64
    return __rdtsc();
#else
    uint64_t value = 0;
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(value));
    return value;
#endif
    KEEL_RT_UNSAFE_END
}

uint64_t threadCpuNanos() noexcept {
    timespec now{};
    KEEL_RT_UNSAFE_BEGIN
    const int result = clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now);
    KEEL_RT_UNSAFE_END
    if (result != 0) {
        return 0;
    }
    return static_cast<uint64_t>(now.tv_sec) * 1000000000ull + static_cast<uint64_t>(now.tv_nsec);
}

CpuTime systemCpuTime() noexcept {
    // Not portable: Linux reads /proc/stat and macOS needs host_statistics, and neither belongs in
    // this file until a benchmark runs on those platforms. Zeroes mean "not reported", and the
    // benchmark runner prints no load rather than a made-up one.
    return {};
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
