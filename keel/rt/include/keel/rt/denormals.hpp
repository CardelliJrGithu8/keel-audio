#pragma once

#include <keel/base/platform.hpp>

#include <cstdint>

#if KEEL_ARCH_X64
#if KEEL_COMPILER_MSVC
#include <intrin.h>
#else
#include <xmmintrin.h>
#endif
#elif KEEL_ARCH_ARM64 && KEEL_COMPILER_MSVC
#include <intrin.h>
#endif

// Denormal suppression (docs/REALTIME_SAFETY.md RS-11). The guard enables flush-to-zero and
// denormals-are-zero (x86) or flush-to-zero (ARM) for its scope and restores the previous state.
// Threads: realtime; allocation-free.

namespace keel::rt {

class DenormalGuard {
public:
    DenormalGuard() noexcept KEEL_RT : saved_(readControl()) { writeControl(saved_ | kFlushMask); }
    ~DenormalGuard() noexcept KEEL_RT { writeControl(saved_); }
    DenormalGuard(const DenormalGuard&) = delete;
    DenormalGuard& operator=(const DenormalGuard&) = delete;

    [[nodiscard]] static bool isFlushEnabled() noexcept KEEL_RT { return (readControl() & kFlushMask) == kFlushMask; }
    /// True where the guard changes the floating-point mode (every supported architecture).
    [[nodiscard]] static constexpr bool supported() noexcept { return true; }
    /// The control word captured at construction (MXCSR or FPCR), for diagnostics and tests.
    [[nodiscard]] uint64_t savedControlWord() const noexcept KEEL_RT { return saved_; }

private:
    friend class DenormalsPreserved;
#if KEEL_ARCH_X64
    static constexpr uint64_t kFlushMask = 0x8040; // MXCSR FTZ (bit 15) | DAZ (bit 6)
    static uint64_t readControl() noexcept KEEL_RT { return _mm_getcsr(); }
    static void writeControl(uint64_t value) noexcept KEEL_RT { _mm_setcsr(static_cast<unsigned int>(value)); }
#else
    static constexpr uint64_t kFlushMask = 1ull << 24; // FPCR.FZ
#if KEEL_COMPILER_MSVC
    static uint64_t readControl() noexcept KEEL_RT { return static_cast<uint64_t>(_ReadStatusReg(ARM64_FPCR)); }
    static void writeControl(uint64_t value) noexcept KEEL_RT {
        _WriteStatusReg(ARM64_FPCR, static_cast<__int64>(value));
    }
#else
    static uint64_t readControl() noexcept KEEL_RT {
        uint64_t value = 0;
        __asm__ volatile("mrs %0, fpcr" : "=r"(value));
        return value;
    }
    static void writeControl(uint64_t value) noexcept KEEL_RT { __asm__ volatile("msr fpcr, %0" : : "r"(value)); }
#endif
#endif

    uint64_t saved_;
};

/// The guard's opposite: flush-to-zero and denormals-are-zero OFF for its scope, then the previous
/// state back. Never on an audio path. It exists for two jobs the guard cannot do.
///
/// - Proving that a realtime entry sets the mode ITSELF. A test that finds flush-to-zero on inside a
///   plug-in's process() proves nothing if the calling thread already had it on - most hosts do, and
///   a test runner may too - so the caller clears it first with this, and only then does "on inside"
///   mean the adapter turned it on. Without it such a test passes whether or not the adapter does
///   anything (the adapter tests in formats/, 2026-09-23, after Bad Memory asked where the guard was).
/// - Measuring what a unit costs when denormals DO occur, which the guard hides.
class DenormalsPreserved {
public:
    DenormalsPreserved() noexcept KEEL_RT : saved_(DenormalGuard::readControl()) {
        DenormalGuard::writeControl(saved_ & ~DenormalGuard::kFlushMask);
    }
    ~DenormalsPreserved() noexcept KEEL_RT { DenormalGuard::writeControl(saved_); }
    DenormalsPreserved(const DenormalsPreserved&) = delete;
    DenormalsPreserved& operator=(const DenormalsPreserved&) = delete;

private:
    uint64_t saved_;
};

} // namespace keel::rt
