#pragma once

#include <keel/base/memory.hpp>

#include <cstdint>
#include <memory>
#include <utility>

// Fixed-capacity object pool. Construction allocates (NonRealtime); acquire() and release() are
// realtime-safe and allocation-free. Threads: one thread at a time (wrap in rt primitives to share).

namespace keel::base {

template <class T>
class Pool {
public:
    Pool() noexcept = default;

    Pool(const NonRealtime& nrt, uint32_t capacity) noexcept {
        if (capacity == 0) {
            return;
        }
        constexpr std::size_t kAlign = alignof(T) > KEEL_CACHE_LINE_SIZE ? alignof(T) : KEEL_CACHE_LINE_SIZE;
        storage_ = static_cast<unsigned char*>(alignedAlloc(nrt, sizeof(T) * capacity, kAlign));
        freeList_ = static_cast<uint32_t*>(alignedAlloc(nrt, sizeof(uint32_t) * capacity, KEEL_CACHE_LINE_SIZE));
        if (storage_ == nullptr || freeList_ == nullptr) {
            alignedFree(storage_);
            alignedFree(freeList_);
            storage_ = nullptr;
            freeList_ = nullptr;
            return;
        }
        capacity_ = capacity;
        freeCount_ = capacity;
        for (uint32_t i = 0; i < capacity; ++i) {
            freeList_[i] = capacity - 1 - i; // index 0 is acquired first
        }
    }

    ~Pool() noexcept {
        KEEL_ASSERT(freeCount_ == capacity_); // every object must be released before destruction
        alignedFree(storage_);
        alignedFree(freeList_);
    }

    Pool(const Pool&) = delete;
    Pool& operator=(const Pool&) = delete;

    Pool(Pool&& other) noexcept
        : storage_(std::exchange(other.storage_, nullptr)), freeList_(std::exchange(other.freeList_, nullptr)),
          capacity_(std::exchange(other.capacity_, 0)), freeCount_(std::exchange(other.freeCount_, 0)) {}

    Pool& operator=(Pool&& other) noexcept {
        if (this != &other) {
            KEEL_ASSERT(freeCount_ == capacity_);
            alignedFree(storage_);
            alignedFree(freeList_);
            storage_ = std::exchange(other.storage_, nullptr);
            freeList_ = std::exchange(other.freeList_, nullptr);
            capacity_ = std::exchange(other.capacity_, 0);
            freeCount_ = std::exchange(other.freeCount_, 0);
        }
        return *this;
    }

    /// Constructs an object in the pool; nullptr when exhausted.
    template <class... Args>
    [[nodiscard]] T* acquire(Args&&... args) noexcept {
        if (freeCount_ == 0) {
            return nullptr;
        }
        const uint32_t index = freeList_[--freeCount_];
        return std::construct_at(slot(index), std::forward<Args>(args)...);
    }

    /// Destroys the object and returns its slot. Ignores nullptr and foreign pointers (checked), and a
    /// second release of the same object where it can be told: always when every slot is already free,
    /// and whenever checks are compiled in.
    void release(T* object) noexcept {
        if (object == nullptr) {
            return;
        }
        KEEL_EXPECT(owns(object));
        if (!owns(object)) {
            return;
        }
        const uint32_t index = indexOf(object);
        // owns() is true of an object already released, so a second release is not a foreign pointer.
        // With every slot free it is certainly one, and until 2026-11-11 it destroyed the object again
        // and wrote its index one past the free list: refused in every build. With other objects still
        // out it can only be told by looking through the free list, which a checked build does; in a
        // build without checks that case stays the caller's bug.
        KEEL_EXPECT(freeCount_ < capacity_);
        if (freeCount_ >= capacity_) {
            return;
        }
#if KEEL_CHECKS_ENABLED
        for (uint32_t i = 0; i < freeCount_; ++i) {
            if (freeList_[i] == index) {
                const bool releasedTwice = true;
                KEEL_EXPECT(!releasedTwice);
                return;
            }
        }
#endif
        std::destroy_at(object);
        freeList_[freeCount_++] = index;
    }

    [[nodiscard]] bool owns(const T* object) const noexcept {
        if (storage_ == nullptr || object == nullptr) {
            return false;
        }
        const auto* bytes = reinterpret_cast<const unsigned char*>(object);
        if (bytes < storage_ || bytes >= storage_ + sizeof(T) * capacity_) {
            return false;
        }
        return static_cast<std::size_t>(bytes - storage_) % sizeof(T) == 0;
    }

    [[nodiscard]] uint32_t capacity() const noexcept { return capacity_; }
    [[nodiscard]] uint32_t available() const noexcept { return freeCount_; }
    [[nodiscard]] uint32_t inUse() const noexcept { return capacity_ - freeCount_; }
    [[nodiscard]] bool valid() const noexcept { return storage_ != nullptr; }

private:
    [[nodiscard]] T* slot(uint32_t index) noexcept {
        return reinterpret_cast<T*>(storage_ + sizeof(T) * index);
    }
    [[nodiscard]] uint32_t indexOf(const T* object) const noexcept {
        return static_cast<uint32_t>(
            static_cast<std::size_t>(reinterpret_cast<const unsigned char*>(object) - storage_) / sizeof(T));
    }

    unsigned char* storage_ = nullptr;
    uint32_t* freeList_ = nullptr;
    uint32_t capacity_ = 0;
    uint32_t freeCount_ = 0;
};

} // namespace keel::base
