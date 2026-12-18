#pragma once

#include <keel/base/platform.hpp>

#include <cstdint>

// Registry of threads currently operating under realtime rules (docs/REALTIME_SAFETY.md RS-1).
// A fixed table keyed by OS thread id replaces thread-local storage, which is forbidden on
// realtime paths (RS-2). Threads: any; every operation is lock-free and allocation-free.

namespace keel::base::rtreg {

inline constexpr uint32_t kMaxRealtimeThreads = 64;

/// Registers the calling thread as realtime. Returns its slot, -1 when the table is full.
/// Idempotent: a registered thread receives its existing slot.
int32_t registerCurrentThread() noexcept KEEL_RT;

/// Releases a slot obtained from registerCurrentThread. Must be called by the same thread.
void unregisterSlot(int32_t slot) noexcept KEEL_RT;

/// Slot of the calling thread, or -1 when it is not registered.
int32_t currentThreadSlot() noexcept KEEL_RT;

inline bool isCurrentThreadRealtime() noexcept KEEL_RT { return currentThreadSlot() >= 0; }

/// Guard allowance depth of a slot; positive means violations are not reported (rt_guard.hpp).
void adjustAllowance(int32_t slot, int32_t delta) noexcept KEEL_RT;
int32_t allowance(int32_t slot) noexcept KEEL_RT;

/// Counts one heap allocation made by the thread holding `slot` (the guard's interposition calls this for the
/// calling thread's slot; a negative slot is ignored). What a registered thread allocated itself, which the guard's
/// global count cannot separate from a worker thread's allocations in the same interval.
void countAllocation(int32_t slot) noexcept KEEL_RT;
/// Allocations counted against `slot` since it was registered; 0 for a negative slot.
uint64_t allocations(int32_t slot) noexcept KEEL_RT;

/// Number of registered threads.
uint32_t registeredCount() noexcept KEEL_RT;

} // namespace keel::base::rtreg
