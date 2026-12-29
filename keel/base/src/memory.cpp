#include <keel/base/memory.hpp>

#include <keel/base/rt_guard.hpp>

#include <atomic>
#include <cstdlib>
#include <cstring>

#if KEEL_OS_WINDOWS
#include <malloc.h>
#endif

namespace keel::base {

namespace {
std::atomic<std::uint64_t> alignedRequests{0};
std::atomic<std::uint64_t> alignedRequestedBytes{0};
} // namespace

std::uint64_t alignedAllocationCount() noexcept { return alignedRequests.load(std::memory_order_relaxed); }
std::uint64_t alignedAllocationBytes() noexcept { return alignedRequestedBytes.load(std::memory_order_relaxed); }

void* alignedAlloc(const NonRealtime& /*nrt*/, std::size_t bytes, std::size_t alignment) noexcept {
    KEEL_EXPECT(isPowerOfTwo(alignment));
    guard::check(guard::Violation::Allocation);
    if (!isPowerOfTwo(alignment)) {
        return nullptr;
    }
    if (bytes == 0) {
        bytes = 1;
    }
    if (alignment < sizeof(void*)) {
        alignment = sizeof(void*);
    }
    alignedRequests.fetch_add(1, std::memory_order_relaxed);
    alignedRequestedBytes.fetch_add(bytes, std::memory_order_relaxed);
#if KEEL_OS_WINDOWS
    void* pointer = _aligned_malloc(bytes, alignment);
#else
    void* pointer = nullptr;
    if (posix_memalign(&pointer, alignment, bytes) != 0) {
        pointer = nullptr;
    }
#endif
    if (pointer != nullptr) {
        std::memset(pointer, 0, bytes); // pre-touch every page (RS-3)
    }
    return pointer;
}

void alignedFree(void* pointer) noexcept {
    if (pointer == nullptr) {
        return;
    }
    guard::check(guard::Violation::Deallocation);
#if KEEL_OS_WINDOWS
    _aligned_free(pointer);
#else
    std::free(pointer);
#endif
}

} // namespace keel::base
