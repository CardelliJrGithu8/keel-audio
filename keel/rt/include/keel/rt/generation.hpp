#pragma once

#include <keel/base/platform.hpp>

#include <atomic>
#include <cstdint>
#include <limits>

// Per-instance generation tracking for safe reclamation (docs/REALTIME_SAFETY.md RS-6).
// The audio thread advances the generation at every block; every realtime thread (audio thread
// and workers) publishes the generation it last finished. Control reclaims an object retired at
// generation G only when every attached realtime thread has finished a generation >= G.

namespace keel::rt {

class GenerationSet {
public:
    static constexpr uint32_t kMaxThreads = 16;
    static constexpr uint64_t kUnbounded = std::numeric_limits<uint64_t>::max();

    GenerationSet() noexcept = default;
    GenerationSet(const GenerationSet&) = delete;
    GenerationSet& operator=(const GenerationSet&) = delete;

    /// Claims a slot for a realtime thread; -1 when all slots are taken. Threads: Control or the
    /// worker itself before its first block.
    [[nodiscard]] int32_t attach() noexcept {
        for (uint32_t i = 0; i < kMaxThreads; ++i) {
            bool expected = false;
            if (slots_[i].active.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
                slots_[i].finished.store(0, std::memory_order_release);
                return static_cast<int32_t>(i);
            }
        }
        return -1;
    }

    /// Releases a slot; the thread must have stopped touching handed-off objects.
    void detach(int32_t slot) noexcept {
        if (slot < 0 || static_cast<uint32_t>(slot) >= kMaxThreads) {
            return;
        }
        slots_[static_cast<uint32_t>(slot)].active.store(false, std::memory_order_release);
    }

    /// Audio thread, at block start: advances and returns the new generation.
    uint64_t advance() noexcept KEEL_RT { return current_.fetch_add(1, std::memory_order_acq_rel) + 1; }

    [[nodiscard]] uint64_t current() const noexcept KEEL_RT { return current_.load(std::memory_order_acquire); }

    /// A realtime thread reports that it has completed all work of `generation`.
    void finish(int32_t slot, uint64_t generation) noexcept KEEL_RT {
        if (slot < 0 || static_cast<uint32_t>(slot) >= kMaxThreads) {
            return;
        }
        slots_[static_cast<uint32_t>(slot)].finished.store(generation, std::memory_order_release);
    }

    [[nodiscard]] uint64_t finished(int32_t slot) const noexcept KEEL_RT {
        if (slot < 0 || static_cast<uint32_t>(slot) >= kMaxThreads) {
            return 0;
        }
        return slots_[static_cast<uint32_t>(slot)].finished.load(std::memory_order_acquire);
    }

    /// Smallest finished generation among attached threads; kUnbounded when none is attached.
    [[nodiscard]] uint64_t minFinished() const noexcept {
        uint64_t minimum = kUnbounded;
        for (const Slot& slot : slots_) {
            if (slot.active.load(std::memory_order_acquire)) {
                const uint64_t finished = slot.finished.load(std::memory_order_acquire);
                if (finished < minimum) {
                    minimum = finished;
                }
            }
        }
        return minimum;
    }

    [[nodiscard]] uint32_t attachedCount() const noexcept {
        uint32_t count = 0;
        for (const Slot& slot : slots_) {
            if (slot.active.load(std::memory_order_acquire)) {
                ++count;
            }
        }
        return count;
    }

private:
    struct alignas(KEEL_CACHE_LINE_SIZE) Slot {
        std::atomic<uint64_t> finished{0};
        std::atomic<bool> active{false};
    };

    Slot slots_[kMaxThreads];
    alignas(KEEL_CACHE_LINE_SIZE) std::atomic<uint64_t> current_{0};
};

} // namespace keel::rt
