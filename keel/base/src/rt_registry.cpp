#include <keel/base/rt_registry.hpp>

#include <keel/base/thread.hpp>

#include <atomic>

namespace keel::base::rtreg {

namespace {

struct alignas(KEEL_CACHE_LINE_SIZE) Slot {
    std::atomic<uint64_t> threadId{0}; // 0 = free
    std::atomic<int32_t> allowance{0};
    std::atomic<uint64_t> allocations{0}; // since registration; written by its own thread only
};

Slot gSlots[kMaxRealtimeThreads];
std::atomic<uint32_t> gHighWater{0}; // one past the highest slot ever used
std::atomic<uint32_t> gCount{0};

} // namespace

int32_t registerCurrentThread() noexcept KEEL_RT {
    const int32_t existing = currentThreadSlot();
    if (existing >= 0) {
        return existing;
    }
    const uint64_t tid = currentThreadId();
    for (uint32_t i = 0; i < kMaxRealtimeThreads; ++i) {
        uint64_t expected = 0;
        if (gSlots[i].threadId.compare_exchange_strong(expected, tid, std::memory_order_acq_rel)) {
            gSlots[i].allowance.store(0, std::memory_order_relaxed);
            gSlots[i].allocations.store(0, std::memory_order_relaxed);
            uint32_t highWater = gHighWater.load(std::memory_order_relaxed);
            while (highWater < i + 1 &&
                   !gHighWater.compare_exchange_weak(highWater, i + 1, std::memory_order_acq_rel)) {
            }
            gCount.fetch_add(1, std::memory_order_relaxed);
            return static_cast<int32_t>(i);
        }
    }
    return -1;
}

void unregisterSlot(int32_t slot) noexcept KEEL_RT {
    if (slot < 0 || static_cast<uint32_t>(slot) >= kMaxRealtimeThreads) {
        return;
    }
    Slot& entry = gSlots[static_cast<uint32_t>(slot)];
    if (entry.threadId.load(std::memory_order_acquire) == 0) {
        return;
    }
    entry.allowance.store(0, std::memory_order_relaxed);
    entry.threadId.store(0, std::memory_order_release);
    gCount.fetch_sub(1, std::memory_order_relaxed);
}

int32_t currentThreadSlot() noexcept KEEL_RT {
    const uint32_t highWater = gHighWater.load(std::memory_order_acquire);
    if (highWater == 0) {
        return -1;
    }
    const uint64_t tid = currentThreadId();
    for (uint32_t i = 0; i < highWater; ++i) {
        if (gSlots[i].threadId.load(std::memory_order_acquire) == tid) {
            return static_cast<int32_t>(i);
        }
    }
    return -1;
}

void adjustAllowance(int32_t slot, int32_t delta) noexcept KEEL_RT {
    if (slot < 0 || static_cast<uint32_t>(slot) >= kMaxRealtimeThreads) {
        return;
    }
    gSlots[static_cast<uint32_t>(slot)].allowance.fetch_add(delta, std::memory_order_acq_rel);
}

int32_t allowance(int32_t slot) noexcept KEEL_RT {
    if (slot < 0 || static_cast<uint32_t>(slot) >= kMaxRealtimeThreads) {
        return 0;
    }
    return gSlots[static_cast<uint32_t>(slot)].allowance.load(std::memory_order_acquire);
}

void countAllocation(int32_t slot) noexcept KEEL_RT {
    if (slot < 0 || static_cast<uint32_t>(slot) >= kMaxRealtimeThreads) {
        return;
    }
    gSlots[static_cast<uint32_t>(slot)].allocations.fetch_add(1, std::memory_order_relaxed);
}

uint64_t allocations(int32_t slot) noexcept KEEL_RT {
    if (slot < 0 || static_cast<uint32_t>(slot) >= kMaxRealtimeThreads) {
        return 0;
    }
    return gSlots[static_cast<uint32_t>(slot)].allocations.load(std::memory_order_relaxed);
}

uint32_t registeredCount() noexcept KEEL_RT { return gCount.load(std::memory_order_acquire); }

} // namespace keel::base::rtreg
