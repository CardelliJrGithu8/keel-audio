#include <keel/base/rt_guard.hpp>

#include <keel/base/rt_registry.hpp>
#include <keel/base/thread.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cwchar>

#if KEEL_OS_WINDOWS
#include <windows.h>
#endif

namespace keel::base::guard {

namespace {

constexpr std::size_t kKinds = static_cast<std::size_t>(Violation::Count);

void defaultHandler(const Report& report) noexcept KEEL_RT {
    // Terminal failure path: the process is about to abort, so the realtime rules are suspended.
    KEEL_RT_UNSAFE_BEGIN
    std::fprintf(stderr, "keel: REALTIME VIOLATION: %s on thread %llu\n", violationName(report.kind),
                 static_cast<unsigned long long>(report.threadId));
    for (uint32_t i = 0; i < report.frameCount; ++i) {
#if KEEL_OS_WINDOWS
        // With the module and the offset into it, which an address alone does not give once the
        // process is gone: `llvm-symbolizer --obj=<module> --relative-address <offset>` names the line.
        HMODULE module = nullptr;
        wchar_t path[MAX_PATH] = {};
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               static_cast<LPCWSTR>(report.frames[i]), &module) != 0 &&
            GetModuleFileNameW(module, path, MAX_PATH) > 0) {
            const wchar_t* leaf = std::wcsrchr(path, L'\\');
            std::fprintf(stderr, "    #%u %p %ls+0x%llx\n", i, report.frames[i], leaf != nullptr ? leaf + 1 : path,
                         static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(report.frames[i]) -
                                                         reinterpret_cast<std::uintptr_t>(module)));
            continue;
        }
#endif
        std::fprintf(stderr, "    #%u %p\n", i, report.frames[i]);
    }
    std::fflush(stderr);
    std::abort();
    KEEL_RT_UNSAFE_END
}

std::atomic<Handler> gHandler{&defaultHandler};

/// One slot per kind, each claimed once. `claimed` is the gate and `ready` says the slot has
/// finished being written, so a reader never sees half a report.
struct FirstSlot {
    std::atomic<bool> claimed{false};
    std::atomic<bool> ready{false};
    Report report{};
};
FirstSlot gFirst[kKinds];
std::atomic<uint64_t> gCounts[kKinds];
std::atomic<uint64_t> gTotal{0};
std::atomic<uint64_t> gAllocations{0};
std::atomic<uint64_t> gAllocationBytes{0};

uint32_t captureFrames(void** frames) noexcept KEEL_RT {
#if KEEL_OS_WINDOWS
    // RtlCaptureStackBackTrace walks the current stack without allocating or locking; it is not
    // annotated by the SDK, so the analysis exemption is explicit here.
    KEEL_RT_UNSAFE_BEGIN
    return static_cast<uint32_t>(RtlCaptureStackBackTrace(2, kMaxFrames, frames, nullptr));
    KEEL_RT_UNSAFE_END
#else
    // Best-effort frame-pointer walk (Debug and Guarded builds keep frame pointers).
    struct Frame {
        Frame* next;
        void* returnAddress;
    };
    uint32_t count = 0;
    auto* frame = static_cast<Frame*>(__builtin_frame_address(0));
    while (frame != nullptr && count < kMaxFrames) {
        if (frame->returnAddress == nullptr) {
            break;
        }
        frames[count++] = frame->returnAddress;
        Frame* next = frame->next;
        if (next <= frame ||
            reinterpret_cast<std::uintptr_t>(next) - reinterpret_cast<std::uintptr_t>(frame) > (1u << 22)) {
            break;
        }
        frame = next;
    }
    return count;
#endif
}

} // namespace

const char* violationName(Violation kind) noexcept KEEL_RT {
    switch (kind) {
    case Violation::Allocation:
        return "heap allocation";
    case Violation::Deallocation:
        return "heap deallocation";
    case Violation::Lock:
        return "blocking lock";
    case Violation::FileIo:
        return "file I/O";
    case Violation::Blocking:
        return "blocking call";
    case Violation::Count:
        break;
    }
    return "unknown";
}

void recordAndContinue(const Report& report) noexcept KEEL_RT {
    const auto slot = static_cast<std::size_t>(report.kind);
    if (slot >= kKinds) {
        return;
    }
    FirstSlot& first = gFirst[slot];
    // The first reporter of this kind claims the slot; everyone after it has nothing to do, which
    // is what keeps a violation inside a loop from costing anything.
    bool expected = false;
    if (!first.claimed.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }
    first.report = report;
    first.ready.store(true, std::memory_order_release);
}

bool firstViolation(Violation kind, Report& out) noexcept {
    const auto slot = static_cast<std::size_t>(kind);
    if (slot >= kKinds || !gFirst[slot].ready.load(std::memory_order_acquire)) {
        return false;
    }
    out = gFirst[slot].report;
    return true;
}

void clearViolations() noexcept {
    for (std::size_t i = 0; i < kKinds; ++i) {
        gFirst[i].ready.store(false, std::memory_order_release);
        gFirst[i].claimed.store(false, std::memory_order_release);
    }
}

void setHandler(Handler handler) noexcept {
    gHandler.store(handler != nullptr ? handler : &defaultHandler, std::memory_order_release);
}

void check(Violation kind) noexcept KEEL_RT {
    const int32_t slot = rtreg::currentThreadSlot();
    if (slot < 0) {
        return;
    }
    if (rtreg::allowance(slot) > 0) {
        return;
    }
    // Suppress nested reports (the handler may allocate while reporting).
    rtreg::adjustAllowance(slot, 1);
    gCounts[static_cast<std::size_t>(kind)].fetch_add(1, std::memory_order_relaxed);
    gTotal.fetch_add(1, std::memory_order_relaxed);

    Report report{};
    report.kind = kind;
    report.threadId = currentThreadId();
    report.frameCount = captureFrames(report.frames);
    gHandler.load(std::memory_order_acquire)(report);

    rtreg::adjustAllowance(slot, -1);
}

uint64_t violationCount(Violation kind) noexcept KEEL_RT {
    if (kind >= Violation::Count) {
        return 0;
    }
    return gCounts[static_cast<std::size_t>(kind)].load(std::memory_order_relaxed);
}

uint64_t totalViolations() noexcept KEEL_RT { return gTotal.load(std::memory_order_relaxed); }

uint64_t allocationCount() noexcept KEEL_RT { return gAllocations.load(std::memory_order_relaxed); }

uint64_t allocationBytes() noexcept KEEL_RT { return gAllocationBytes.load(std::memory_order_relaxed); }

uint64_t threadAllocationCount() noexcept KEEL_RT { return rtreg::allocations(rtreg::currentThreadSlot()); }

void noteAllocation(std::size_t bytes) noexcept KEEL_RT {
    gAllocations.fetch_add(1, std::memory_order_relaxed);
    gAllocationBytes.fetch_add(bytes, std::memory_order_relaxed);
    // Beside the global count, against the calling thread's registration when it has one, so that a render can
    // count the thread that calls process() alone. Until a thread first registers this is one atomic load; after
    // that, the same scan of the registry that check() makes next.
    rtreg::countAllocation(rtreg::currentThreadSlot());
}

void resetCounters() noexcept {
    for (auto& counter : gCounts) {
        counter.store(0, std::memory_order_relaxed);
    }
    gTotal.store(0, std::memory_order_relaxed);
}

ScopedAllow::ScopedAllow() noexcept KEEL_RT : slot_(rtreg::currentThreadSlot()) {
    if (slot_ >= 0) {
        rtreg::adjustAllowance(slot_, 1);
    }
}

ScopedAllow::~ScopedAllow() noexcept KEEL_RT {
    if (slot_ >= 0) {
        rtreg::adjustAllowance(slot_, -1);
    }
}

} // namespace keel::base::guard
