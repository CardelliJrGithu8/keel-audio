#pragma once

#include <keel/base/assert.hpp>
#include <keel/rt/generation.hpp>
#include <keel/rt/spsc_queue.hpp>

#include <atomic>
#include <concepts>
#include <cstdint>
#include <memory>

// Ownership transfer from Control to the realtime side and back (RS-6).
//   Control:  publish(object) writes the pending slot (exchange); a superseded object that was
//             never adopted comes back to the caller for deletion.
//   Realtime: adopt(generation) at the block boundary takes the pending object, retires the
//             previous active one tagged with the last generation it was used in, and returns the
//             active object. Adoption is skipped (and counted) when the retire lane is full.
//   Control:  reclaim() deletes retired objects whose tag every attached realtime thread has
//             finished and that say they are releasable, when the type says so
//             (T::releasable(): a plan whose task set a dispatched worker still holds stays,
//             because a worker parked before it entered the set is invisible to the
//             generations); drainAll() deletes everything once the realtime side is quiescent.
// Threads: as annotated; the retire lane is an SPSC queue from the audio thread to Control.

namespace keel::rt {

/// An object that can say whether a realtime borrower may still reach it after retirement.
template <class T>
concept HandoffReleasable = requires(const T& object) {
    { object.releasable() } noexcept -> std::convertible_to<bool>;
};

template <class T>
class Handoff {
public:
    Handoff() noexcept = default;

    Handoff(const base::NonRealtime& nrt, GenerationSet& generations, uint32_t retireCapacity) noexcept
        : retire_(nrt, retireCapacity), generations_(&generations) {}

    /// Deletes every owned object. The realtime side must be quiescent (RS-6).
    ~Handoff() noexcept { drainAll(); }

    Handoff(const Handoff&) = delete;
    Handoff& operator=(const Handoff&) = delete;

    // --- Control ----------------------------------------------------------------------------------

    /// Publishes `object` for adoption; returns a previously pending object that was never adopted.
    [[nodiscard]] std::unique_ptr<T> publish(std::unique_ptr<T> object) noexcept {
        T* previous = pending_.exchange(object.release(), std::memory_order_acq_rel);
        return std::unique_ptr<T>(previous);
    }

    /// Deletes retired objects that no attached realtime thread can still reference; returns the count.
    uint32_t reclaim() noexcept {
        const uint64_t safe = generations_ != nullptr ? generations_->minFinished() : GenerationSet::kUnbounded;
        uint32_t count = 0;
        for (;;) {
            const Retired* entry = retire_.peek();
            if (entry == nullptr || entry->generation > safe) {
                break;
            }
            if constexpr (HandoffReleasable<T>) {
                if (!entry->object->releasable()) {
                    break; // a borrower the generations cannot see; the lane keeps its order
                }
            }
            delete entry->object;
            retire_.discard();
            ++count;
        }
        return count;
    }

    /// Deletes pending, active and retired objects. Only when the realtime side is quiescent.
    void drainAll() noexcept {
        delete pending_.exchange(nullptr, std::memory_order_acq_rel);
        delete active_;
        active_ = nullptr;
        for (;;) {
            const Retired* entry = retire_.peek();
            if (entry == nullptr) {
                break;
            }
            delete entry->object;
            retire_.discard();
        }
    }

    [[nodiscard]] bool hasPending() const noexcept { return pending_.load(std::memory_order_acquire) != nullptr; }
    [[nodiscard]] uint32_t retiredCount() const noexcept { return retire_.size(); }
    [[nodiscard]] uint64_t skippedAdoptions() const noexcept { return skipped_.load(std::memory_order_relaxed); }
    [[nodiscard]] uint64_t adoptions() const noexcept { return adoptions_.load(std::memory_order_relaxed); }

    // --- Realtime (audio thread) --------------------------------------------------------------------

    /// At the start of block `generation`: adopts a pending object if the retire lane has room.
    [[nodiscard]] T* adopt(uint64_t generation) noexcept KEEL_RT {
        if (pending_.load(std::memory_order_acquire) == nullptr) {
            return active_;
        }
        if (active_ != nullptr && retire_.size() >= retire_.capacity()) {
            skipped_.fetch_add(1, std::memory_order_relaxed);
            return active_;
        }
        T* next = pending_.exchange(nullptr, std::memory_order_acq_rel);
        if (next == nullptr) {
            return active_;
        }
        if (active_ != nullptr) {
            const bool retired = retire_.emplace(Retired{active_, generation - 1});
            KEEL_ASSERT(retired); // room was checked above; Control only ever removes entries
            static_cast<void>(retired);
        }
        active_ = next;
        adoptions_.fetch_add(1, std::memory_order_relaxed);
        return active_;
    }

    [[nodiscard]] T* active() const noexcept KEEL_RT { return active_; }

private:
    struct Retired {
        T* object;
        uint64_t generation;
    };

    std::atomic<T*> pending_{nullptr};
    T* active_ = nullptr;
    SpscQueue<Retired> retire_;
    GenerationSet* generations_ = nullptr;
    std::atomic<uint64_t> skipped_{0};
    std::atomic<uint64_t> adoptions_{0};
};

} // namespace keel::rt
