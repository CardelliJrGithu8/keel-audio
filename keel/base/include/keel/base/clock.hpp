#pragma once

#include <keel/base/roles.hpp>

#include <cstdint>

// Time sources. Threads: any; monotonicNanos and cycleCount are realtime-safe.

namespace keel::base {

/// A span of time in whole milliseconds: what a non-realtime wait with a deadline takes (a job
/// group's waitIdle and closeWith, ConditionVariable::waitFor). Threads: any; a plain value.
struct Milliseconds {
    uint32_t count = 0;

    [[nodiscard]] constexpr uint64_t nanos() const noexcept {
        return static_cast<uint64_t>(count) * 1'000'000u;
    }
};

/// Monotonic wall time in nanoseconds since an unspecified epoch.
uint64_t monotonicNanos() noexcept KEEL_RT;

/// CPU cycle counter (TSC on x86-64, the virtual counter on ARM64). Frequency is not the core
/// clock; use calibrateNanosPerCycle for conversion.
uint64_t cycleCount() noexcept KEEL_RT;

/// Measures the ratio between monotonicNanos and cycleCount over roughly 20 ms.
double calibrateNanosPerCycle(const NonRealtime& nrt) noexcept;

/// Nanoseconds this THREAD has spent on a core (kernel and user), since an unspecified epoch.
///
/// Not realtime-safe and not for an audio path: it is a system call. It exists because wall time
/// alone cannot tell a slow machine from a busy one. Compared against monotonicNanos over the same
/// span it gives the fraction of elapsed time the thread was actually running, which is the one
/// signal that catches a UNIFORM slowdown - several sustained compiles descheduling every sample
/// alike. A statistic taken within a run cannot see that, because a uniformly scaled run is
/// self-consistent (keel/bench/statistics.hpp, and A Moment In Time's measurements on 2026-09-21:
/// 5.98 % of budget at full load and 2.61 % at a third of it, both reporting an even distribution).
uint64_t threadCpuNanos() noexcept;

/// How busy the WHOLE MACHINE has been, as nanoseconds of CPU time across every core since an
/// unspecified epoch: `busy` excludes idle, `total` includes it. Sample twice and divide the
/// differences for the load over an interval. Zeroes where the platform does not report it. Not
/// realtime-safe.
///
/// This exists because the two cheaper signals do not work, and both were measured here rather than
/// reasoned about (2026-09-21):
///
///   - the spread of a run's own samples (keel/bench, `busy`) sees interference that hits some calls
///     and not others, and is blind to a uniform slowdown, because a uniformly scaled run is
///     self-consistent. A Moment In Time measured 5.98 % of budget at full load and 2.61 % at a
///     third of it, both reporting an even distribution;
///   - the fraction of elapsed time the thread held a core (threadCpuNanos) misses it too when the
///     load is elsewhere: with the benchmark pinned to 16 logical processors and 32 spinning threads
///     on the machine, occupancy read 100 % while the median was 46 % above its idle value. The
///     thread kept its core; what got slower was everything around it.
///
/// A per-thread cycle count was tried as a third and rejected: QueryThreadCycleTime is derived from
/// the invariant TSC on this machine, so the "effective clock" it implies read 2.41 GHz idle against
/// 2.28 GHz fully loaded - the TSC rate either way, and nothing about the core's real speed.
struct CpuTime {
    uint64_t busy = 0;
    uint64_t total = 0;
};
CpuTime systemCpuTime() noexcept;

} // namespace keel::base
