#include <keel/rt/wake.hpp>

#include <keel/base/rt_guard.hpp>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <intrin.h>
#elif defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#endif

namespace keel::rt {

void wakeWorkers(std::atomic<std::uint64_t>& epoch) noexcept KEEL_RT {
    // The one sanctioned kernel call on a realtime thread: a wake never blocks, but the guard
    // would flag the system call, so it runs inside ScopedAllow, and the static analysis would
    // flag the call, so it sits in the exemption region (RS-5, RS-7). Nothing here disables
    // RealtimeSanitizer yet; RS-5 records that as not implemented and not verified.
    base::guard::ScopedAllow allow;
    KEEL_RT_UNSAFE_BEGIN
#if defined(_WIN32)
    WakeByAddressAll(static_cast<void*>(&epoch));
#else
    epoch.notify_all();
#endif
    KEEL_RT_UNSAFE_END
}

void parkOn(std::atomic<std::uint64_t>& epoch, std::uint64_t seen) noexcept KEEL_BLOCKING {
#if defined(_WIN32)
    // Compares and sleeps atomically: a wake between the caller's last check and this call is
    // not lost, because the value no longer equals `seen`.
    static_cast<void>(WaitOnAddress(static_cast<void*>(&epoch), static_cast<void*>(&seen), sizeof(seen), INFINITE));
#else
    epoch.wait(seen, std::memory_order_acquire);
#endif
}

void spinPause() noexcept KEEL_RT {
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
    _mm_pause();
#elif defined(__x86_64__) || defined(__i386__)
    _mm_pause();
#elif defined(_MSC_VER) && defined(_M_ARM64)
    __yield();
#elif defined(__aarch64__)
    asm volatile("yield" ::: "memory");
#endif
}

} // namespace keel::rt
