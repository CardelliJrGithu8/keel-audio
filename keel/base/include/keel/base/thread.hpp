#pragma once

#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>

#include <atomic>
#include <cstdint>

// Threads and scheduling. Threads: creation, join and priority changes are non-realtime;
// currentThreadId is realtime-safe. Realtime priority is applied only to Keel-created threads
// (docs/REALTIME_SAFETY.md §6).

namespace keel::base {

using ThreadId = uint64_t;

/// OS thread id of the calling thread.
ThreadId currentThreadId() noexcept KEEL_RT;

enum class ThreadPriority : uint8_t {
    Normal,
    High,
    Realtime,
    /// Below normal, and never the OS's background mode, which would also lower the thread's I/O
    /// and memory priority (the job pool's default, ADR-0050 rule 9). Windows only so far.
    BelowNormal,
};

/// Opaque state needed to restore a thread's scheduling after enterRealtimePriority.
struct PriorityState {
    void* opaque = nullptr;
    int savedPolicy = 0;
    int savedPriority = 0;
};

Status setCurrentThreadName(const NonRealtime& nrt, const char* name) noexcept;
Status setCurrentThreadAffinity(const NonRealtime& nrt, uint64_t mask) noexcept;

/// Applies a scheduling class to the calling thread. Realtime uses MMCSS "Pro Audio" on Windows,
/// the time-constraint policy on macOS and SCHED_FIFO on Linux; failure is reported so that the
/// caller can fall back to serial execution (RS-5).
Status setCurrentThreadPriority(const NonRealtime& nrt, ThreadPriority priority, PriorityState& state) noexcept;
void restoreCurrentThreadPriority(PriorityState& state) noexcept;

uint32_t hardwareThreadCount() noexcept;
/// The logical processors of the most performant core class (hybrid CPUs: the performance
/// cores; otherwise every core), as an affinity mask over the first processor group. 0 when
/// the platform does not report core classes. A benchmark pins itself with it; audio threads
/// should not (docs/REALTIME_SAFETY.md: leave scheduling to the host and MMCSS).
uint64_t performanceCoreMask(const NonRealtime& nrt) noexcept;
void sleepMillis(const NonRealtime& nrt, uint32_t milliseconds) noexcept;
void yieldThread() noexcept KEEL_BLOCKING;

using ThreadEntry = void (*)(void* context) noexcept;

/// A joinable OS thread running a function pointer with a context. The Thread object must
/// outlive the running thread and be joined before destruction.
class Thread {
public:
    Thread() noexcept = default;
    ~Thread() noexcept;
    Thread(const Thread&) = delete;
    Thread& operator=(const Thread&) = delete;
    Thread(Thread&&) = delete;
    Thread& operator=(Thread&&) = delete;

    Status start(const NonRealtime& nrt, const char* name, ThreadEntry entry, void* context,
                 ThreadPriority priority = ThreadPriority::Normal) noexcept;
    void join(const NonRealtime& nrt) noexcept;
    [[nodiscard]] bool joinable() const noexcept { return handle_ != nullptr; }
    [[nodiscard]] ThreadId id() const noexcept { return id_.load(std::memory_order_acquire); }
    /// Result of applying the requested priority inside the thread (valid after the thread started).
    [[nodiscard]] Status priorityStatus() const noexcept { return priorityStatus_; }

private:
    friend struct ThreadLaunch;

    ThreadEntry entry_ = nullptr;
    void* context_ = nullptr;
    char name_[64] = {};
    ThreadPriority priority_ = ThreadPriority::Normal;
    void* handle_ = nullptr;
    std::atomic<ThreadId> id_{0};
    Status priorityStatus_{};
};

} // namespace keel::base
