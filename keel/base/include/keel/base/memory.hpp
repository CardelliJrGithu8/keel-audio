#pragma once

#include <keel/base/roles.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>

// Aligned heap allocation. Allocation requires the NonRealtime token; deallocation is checked by
// the RT guard at runtime because deleters cannot carry a token (RS-15: destructors of objects
// reachable from realtime paths run on Control after retirement).

namespace keel::base {

/// Allocates `bytes` with the given power-of-two alignment (at least sizeof(void*)).
/// Returns nullptr on failure. The memory is pre-touched so that later use cannot page-fault.
[[nodiscard]] void* alignedAlloc(const NonRealtime& nrt, std::size_t bytes, std::size_t alignment) noexcept;

/// Frees memory from alignedAlloc. Accepts nullptr.
void alignedFree(void* pointer) noexcept;

struct AlignedDeleter {
    void operator()(void* pointer) const noexcept { alignedFree(pointer); }
};

/// Owning pointer to an aligned block of trivially destructible elements.
template <class T>
using UniqueAligned = std::unique_ptr<T, AlignedDeleter>;

/// Allocates an aligned array of `count` elements of trivially destructible T (uninitialised).
template <class T>
[[nodiscard]] UniqueAligned<T[]> allocateAlignedArray(const NonRealtime& nrt, std::size_t count,
                                                       std::size_t alignment = KEEL_CACHE_LINE_SIZE) noexcept {
    static_assert(std::is_trivially_destructible_v<T>, "allocateAlignedArray requires trivially destructible T");
    const std::size_t align = alignment < alignof(T) ? alignof(T) : alignment;
    return UniqueAligned<T[]>(static_cast<T*>(alignedAlloc(nrt, count * sizeof(T), align)));
}

/// Cumulative count and bytes of every request made through alignedAlloc() since the process
/// started, whether or not it succeeded, in every build. The realtime guard's interposition sees
/// operator new and not the CRT's aligned allocator, so a unit that reports its memoryBytes() is
/// checked against these: prepare it, difference the counters, compare.
[[nodiscard]] std::uint64_t alignedAllocationCount() noexcept;
[[nodiscard]] std::uint64_t alignedAllocationBytes() noexcept;

[[nodiscard]] constexpr bool isPowerOfTwo(std::size_t value) noexcept {
    return value != 0 && (value & (value - 1)) == 0;
}

[[nodiscard]] constexpr std::size_t alignUp(std::size_t value, std::size_t alignment) noexcept {
    return (value + alignment - 1) & ~(alignment - 1);
}

} // namespace keel::base
