#pragma once

#include <keel/base/memory.hpp>

#include <cstddef>
#include <cstdint>
#include <utility>

// Bump allocator over one pre-faulted block. Construction allocates (NonRealtime); allocate() and
// reset() are realtime-safe and wait-free. Used as rt::BlockArena, reset at every block boundary.
// Threads: construction and destruction on Control; use by one thread at a time.

namespace keel::base {

class Arena {
public:
    Arena() noexcept = default;

    Arena(const NonRealtime& nrt, std::size_t capacity) noexcept {
        if (capacity == 0) {
            return;
        }
        base_ = static_cast<unsigned char*>(alignedAlloc(nrt, capacity, KEEL_CACHE_LINE_SIZE));
        capacity_ = base_ != nullptr ? capacity : 0;
    }

    ~Arena() noexcept { alignedFree(base_); }

    Arena(const Arena&) = delete;
    Arena& operator=(const Arena&) = delete;

    Arena(Arena&& other) noexcept
        : base_(std::exchange(other.base_, nullptr)), capacity_(std::exchange(other.capacity_, 0)),
          used_(std::exchange(other.used_, 0)) {}

    Arena& operator=(Arena&& other) noexcept {
        if (this != &other) {
            alignedFree(base_);
            base_ = std::exchange(other.base_, nullptr);
            capacity_ = std::exchange(other.capacity_, 0);
            used_ = std::exchange(other.used_, 0);
        }
        return *this;
    }

    /// Returns `bytes` of storage aligned to `alignment`, or nullptr when exhausted.
    [[nodiscard]] void* allocate(std::size_t bytes, std::size_t alignment = 16) noexcept KEEL_RT {
        KEEL_EXPECT(isPowerOfTwo(alignment));
        if (base_ == nullptr) {
            return nullptr;
        }
        const std::uintptr_t start = reinterpret_cast<std::uintptr_t>(base_) + used_;
        const std::uintptr_t aligned = (start + alignment - 1) & ~(static_cast<std::uintptr_t>(alignment) - 1);
        const std::uintptr_t end = aligned + bytes;
        const std::uintptr_t limit = reinterpret_cast<std::uintptr_t>(base_) + capacity_;
        if (end > limit || end < aligned) {
            return nullptr;
        }
        used_ = static_cast<std::size_t>(end - reinterpret_cast<std::uintptr_t>(base_));
        return reinterpret_cast<void*>(aligned);
    }

    /// Uninitialised storage for `count` elements of T, or nullptr when exhausted.
    template <class T>
    [[nodiscard]] T* allocateArray(std::size_t count, std::size_t alignment = alignof(T)) noexcept KEEL_RT {
        return static_cast<T*>(allocate(count * sizeof(T), alignment < alignof(T) ? alignof(T) : alignment));
    }

    /// Releases everything allocated since construction or the last reset.
    void reset() noexcept KEEL_RT { used_ = 0; }

    [[nodiscard]] std::size_t used() const noexcept KEEL_RT { return used_; }
    [[nodiscard]] std::size_t capacity() const noexcept KEEL_RT { return capacity_; }
    [[nodiscard]] std::size_t remaining() const noexcept KEEL_RT { return capacity_ - used_; }
    [[nodiscard]] bool valid() const noexcept KEEL_RT { return base_ != nullptr; }

private:
    unsigned char* base_ = nullptr;
    std::size_t capacity_ = 0;
    std::size_t used_ = 0;
};

} // namespace keel::base
