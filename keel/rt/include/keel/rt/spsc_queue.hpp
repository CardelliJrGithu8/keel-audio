#pragma once

#include <keel/base/memory.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

// Wait-free single-producer single-consumer queue with capacity fixed at construction (RS-4).
// Storage is allocated once (NonRealtime); push and pop never allocate. A full queue rejects the
// push (returns false) so the caller applies its overflow policy (RS-13).
// Threads: exactly one producer thread and one consumer thread at a time; construction,
// destruction and moves on Control while no producer or consumer is active.

namespace keel::rt {

template <class T>
class SpscQueue {
    static_assert(std::is_nothrow_move_constructible_v<T>, "SpscQueue elements must be nothrow move constructible");

public:
    SpscQueue() noexcept = default;

    /// Capacity is rounded up to a power of two (at least 2).
    SpscQueue(const base::NonRealtime& nrt, uint32_t capacity) noexcept {
        if (capacity == 0) {
            return;
        }
        uint32_t rounded = 2;
        while (rounded < capacity && rounded < (1u << 30)) {
            rounded <<= 1;
        }
        constexpr std::size_t kAlign = alignof(T) > KEEL_CACHE_LINE_SIZE ? alignof(T) : KEEL_CACHE_LINE_SIZE;
        slots_ = static_cast<T*>(base::alignedAlloc(nrt, sizeof(T) * rounded, kAlign));
        if (slots_ == nullptr) {
            return;
        }
        capacity_ = rounded;
        mask_ = rounded - 1;
    }

    ~SpscQueue() noexcept {
        clear();
        base::alignedFree(slots_);
    }

    SpscQueue(const SpscQueue&) = delete;
    SpscQueue& operator=(const SpscQueue&) = delete;

    SpscQueue(SpscQueue&& other) noexcept
        : head_(other.head_.load(std::memory_order_relaxed)), consumerCachedTail_(other.consumerCachedTail_),
          tail_(other.tail_.load(std::memory_order_relaxed)), producerCachedHead_(other.producerCachedHead_),
          slots_(std::exchange(other.slots_, nullptr)), mask_(std::exchange(other.mask_, 0)),
          capacity_(std::exchange(other.capacity_, 0)) {
        other.head_.store(0, std::memory_order_relaxed);
        other.tail_.store(0, std::memory_order_relaxed);
        other.consumerCachedTail_ = 0;
        other.producerCachedHead_ = 0;
    }

    SpscQueue& operator=(SpscQueue&& other) noexcept {
        if (this != &other) {
            clear();
            base::alignedFree(slots_);
            head_.store(other.head_.load(std::memory_order_relaxed), std::memory_order_relaxed);
            tail_.store(other.tail_.load(std::memory_order_relaxed), std::memory_order_relaxed);
            consumerCachedTail_ = other.consumerCachedTail_;
            producerCachedHead_ = other.producerCachedHead_;
            slots_ = std::exchange(other.slots_, nullptr);
            mask_ = std::exchange(other.mask_, 0);
            capacity_ = std::exchange(other.capacity_, 0);
            other.head_.store(0, std::memory_order_relaxed);
            other.tail_.store(0, std::memory_order_relaxed);
            other.consumerCachedTail_ = 0;
            other.producerCachedHead_ = 0;
        }
        return *this;
    }

    // --- producer ---------------------------------------------------------------------------------

    template <class... Args>
    [[nodiscard]] bool emplace(Args&&... args) noexcept {
        const uint32_t tail = tail_.load(std::memory_order_relaxed);
        if (tail - producerCachedHead_ >= capacity_) {
            producerCachedHead_ = head_.load(std::memory_order_acquire);
            if (tail - producerCachedHead_ >= capacity_) {
                return false;
            }
        }
        std::construct_at(slots_ + (tail & mask_), std::forward<Args>(args)...);
        tail_.store(tail + 1, std::memory_order_release);
        return true;
    }

    [[nodiscard]] bool push(const T& value) noexcept { return emplace(value); }
    [[nodiscard]] bool push(T&& value) noexcept { return emplace(std::move(value)); }

    // --- consumer ---------------------------------------------------------------------------------

    [[nodiscard]] bool pop(T& out) noexcept {
        T* slot = peek();
        if (slot == nullptr) {
            return false;
        }
        out = std::move(*slot);
        discard();
        return true;
    }

    /// Oldest element without removing it, or nullptr when empty.
    [[nodiscard]] T* peek() noexcept {
        const uint32_t head = head_.load(std::memory_order_relaxed);
        if (head == consumerCachedTail_) {
            consumerCachedTail_ = tail_.load(std::memory_order_acquire);
            if (head == consumerCachedTail_) {
                return nullptr;
            }
        }
        return slots_ + (head & mask_);
    }

    /// Removes the oldest element (after a successful peek).
    void discard() noexcept {
        const uint32_t head = head_.load(std::memory_order_relaxed);
        if (head == consumerCachedTail_) {
            consumerCachedTail_ = tail_.load(std::memory_order_acquire);
            if (head == consumerCachedTail_) {
                return;
            }
        }
        std::destroy_at(slots_ + (head & mask_));
        head_.store(head + 1, std::memory_order_release);
    }

    /// Consumer-side removal of every element.
    void clear() noexcept {
        while (peek() != nullptr) {
            discard();
        }
    }

    // --- observers (approximate when both sides are active) ---------------------------------------

    [[nodiscard]] uint32_t size() const noexcept {
        return tail_.load(std::memory_order_acquire) - head_.load(std::memory_order_acquire);
    }
    [[nodiscard]] bool empty() const noexcept { return size() == 0; }
    [[nodiscard]] bool full() const noexcept { return size() >= capacity_; }
    [[nodiscard]] uint32_t capacity() const noexcept { return capacity_; }
    [[nodiscard]] bool valid() const noexcept { return slots_ != nullptr; }

private:
    alignas(KEEL_CACHE_LINE_SIZE) std::atomic<uint32_t> head_{0}; // consumer position
    uint32_t consumerCachedTail_ = 0;
    alignas(KEEL_CACHE_LINE_SIZE) std::atomic<uint32_t> tail_{0}; // producer position
    uint32_t producerCachedHead_ = 0;
    alignas(KEEL_CACHE_LINE_SIZE) T* slots_ = nullptr;
    uint32_t mask_ = 0;
    uint32_t capacity_ = 0;
};

} // namespace keel::rt
