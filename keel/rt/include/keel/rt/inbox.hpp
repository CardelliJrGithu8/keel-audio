#pragma once

#include <keel/base/bounded_vector.hpp>
#include <keel/rt/spsc_queue.hpp>

#include <atomic>
#include <cstdint>
#include <limits>
#include <utility>

// Multi-producer inbox for a single realtime consumer (docs/ARCHITECTURE.md §5, RS-14).
// Each registered producer owns one SPSC lane; items carry a global sequence number so the
// consumer drains lanes in a defined order (ascending sequence among the items present).
// Threads: registerProducer on Control; push from the registered producer's thread; drain from
// the single consumer.

namespace keel::rt {

template <class T>
class Inbox {
public:
    using ProducerId = int32_t;

    Inbox() noexcept = default;

    Inbox(const base::NonRealtime& nrt, uint32_t maxProducers, uint32_t laneCapacity) noexcept
        : lanes_(nrt, maxProducers) {
        for (uint32_t i = 0; i < maxProducers; ++i) {
            if (lanes_.emplaceBack(nrt, laneCapacity) == nullptr) {
                break;
            }
        }
    }

    /// Claims a lane. Returns -1 when every lane is taken. Threads: Control.
    [[nodiscard]] ProducerId registerProducer() noexcept {
        const uint32_t index = producerCount_.fetch_add(1, std::memory_order_acq_rel);
        if (index >= lanes_.size()) {
            producerCount_.fetch_sub(1, std::memory_order_acq_rel);
            return -1;
        }
        return static_cast<ProducerId>(index);
    }

    /// Enqueues from the producer's own thread. Returns false (and counts a drop) when its lane is full.
    [[nodiscard]] bool push(ProducerId producer, const T& value) noexcept {
        if (producer < 0 || static_cast<uint32_t>(producer) >= lanes_.size()) {
            return false;
        }
        const uint64_t sequence = nextSequence_.fetch_add(1, std::memory_order_relaxed);
        if (!lanes_[static_cast<uint32_t>(producer)].emplace(Item{sequence, value})) {
            dropped_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        return true;
    }

    /// Consumer: invokes fn(T&) for the items pending when it is called, in ascending sequence
    /// order, and returns the count. Bounded at entry: items pushed while it runs wait for the next
    /// drain, so a producer that keeps pace with the consumer cannot hold it here (RS-2). It looped
    /// until every lane was empty until 2026-09-30, a bound set by the producers' rate.
    template <class Fn>
    uint32_t drain(Fn&& fn) noexcept {
        uint32_t count = 0;
        const uint32_t lanes = activeLanes();
        const uint32_t limit = pending();
        while (count < limit) {
            int32_t best = -1;
            uint64_t bestSequence = std::numeric_limits<uint64_t>::max();
            for (uint32_t i = 0; i < lanes; ++i) {
                const Item* item = lanes_[i].peek();
                if (item != nullptr && item->sequence < bestSequence) {
                    bestSequence = item->sequence;
                    best = static_cast<int32_t>(i);
                }
            }
            if (best < 0) {
                break;
            }
            SpscQueue<Item>& lane = lanes_[static_cast<uint32_t>(best)];
            fn(lane.peek()->value);
            lane.discard();
            ++count;
        }
        return count;
    }

    [[nodiscard]] uint32_t pending() const noexcept {
        uint32_t total = 0;
        const uint32_t lanes = activeLanes();
        for (uint32_t i = 0; i < lanes; ++i) {
            total += lanes_[i].size();
        }
        return total;
    }

    [[nodiscard]] uint64_t dropped() const noexcept { return dropped_.load(std::memory_order_relaxed); }
    [[nodiscard]] uint32_t maxProducers() const noexcept { return lanes_.size(); }
    [[nodiscard]] bool valid() const noexcept { return lanes_.size() > 0; }

private:
    struct Item {
        uint64_t sequence;
        T value;
    };

    [[nodiscard]] uint32_t activeLanes() const noexcept {
        const uint32_t registered = producerCount_.load(std::memory_order_acquire);
        return registered < lanes_.size() ? registered : lanes_.size();
    }

    base::BoundedVector<SpscQueue<Item>> lanes_;
    std::atomic<uint32_t> producerCount_{0};
    std::atomic<uint64_t> nextSequence_{1};
    std::atomic<uint64_t> dropped_{0};
};

} // namespace keel::rt
