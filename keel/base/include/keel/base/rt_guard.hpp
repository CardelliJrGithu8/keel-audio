#pragma once

#include <keel/base/platform.hpp>

#include <cstddef>
#include <cstdint>

// The RT guard (docs/REALTIME_SAFETY.md RS-8, enforcement layer L4).
// Interposed operations call check(kind); when the calling thread is registered as realtime and
// no ScopedAllow is active on it, a violation is recorded, counted and passed to the handler.
// The Guarded configuration compiles the allocation interposition (src/guard/guard_new.cpp) into
// every executable and bundle; the wrappers in base (Mutex, File, alignedAlloc) call check() in
// every configuration where the guard is compiled in.

namespace keel::base::guard {

enum class Violation : uint8_t {
    Allocation,
    Deallocation,
    Lock,
    FileIo,
    Blocking,
    Count,
};

inline constexpr uint32_t kMaxFrames = 32;

struct Report {
    Violation kind;
    uint64_t threadId;
    uint32_t frameCount;
    void* frames[kMaxFrames];
};

using Handler = void (*)(const Report& report) noexcept KEEL_RT;

/// True when the guard's interposition is compiled into this artifact.
constexpr bool isCompiledIn() noexcept { return KEEL_GUARDED != 0; }

/// Installs the violation handler; nullptr restores the default (print and abort). Threads: Control.
void setHandler(Handler handler) noexcept;

/// The handler a shipped bundle installs (docs/REALTIME_SAFETY.md RS-8). It records the first
/// violation of each kind and returns, so a product's mistake costs its author a defect report
/// rather than costing the user their session: aborting a host takes every unsaved project in it
/// down, which is worse than the violation. It writes nothing and locks nothing, so it is safe on
/// the thread it is reporting about. The counters (violationCount, totalViolations) are kept by
/// check() and count every violation, not only the first of each kind.
void recordAndContinue(const Report& report) noexcept KEEL_RT;

/// The first violation of `kind` that recordAndContinue saw, if any. Threads: Control; a product
/// polls it off the audio thread to surface what happened.
[[nodiscard]] bool firstViolation(Violation kind, Report& out) noexcept;
/// Forgets what recordAndContinue recorded; the counters are separate (resetCounters).
void clearViolations() noexcept;

/// Reports a violation when the calling thread is realtime and not inside a ScopedAllow.
void check(Violation kind) noexcept KEEL_RT;

uint64_t violationCount(Violation kind) noexcept KEEL_RT;
uint64_t totalViolations() noexcept KEEL_RT;
void resetCounters() noexcept;

/// Returns a static name for a violation kind.
const char* violationName(Violation kind) noexcept KEEL_RT;

/// Total heap allocations observed by the interposed allocation functions (guarded builds only;
/// always 0 otherwise). Used by the benchmark harness to report allocations per iteration.
uint64_t allocationCount() noexcept KEEL_RT;
/// Bytes requested by every allocation seen by the interposition (cumulative; not live bytes).
uint64_t allocationBytes() noexcept KEEL_RT;
/// The allocations the CALLING thread made while registered as realtime (rt_registry.hpp), since its registration;
/// 0 for a thread that is not registered, and always 0 outside guarded builds. allocationCount() counts every thread,
/// so it cannot tell the thread that calls process() from a worker of the model's: a render read 450 "allocations in
/// process()" that were all UnReal Reverb's worker's (2026-09-28). This one can.
uint64_t threadAllocationCount() noexcept KEEL_RT;
/// Called by the interposed allocation functions.
void noteAllocation(std::size_t bytes) noexcept KEEL_RT;

/// Suppresses reports on the calling realtime thread for the scope. Used only by sanctioned
/// primitives (the violation reporter itself, rt::wakeWorker); never by product code.
class ScopedAllow {
public:
    ScopedAllow() noexcept KEEL_RT;
    ~ScopedAllow() noexcept KEEL_RT;
    ScopedAllow(const ScopedAllow&) = delete;
    ScopedAllow& operator=(const ScopedAllow&) = delete;

private:
    int32_t slot_;
};

} // namespace keel::base::guard
