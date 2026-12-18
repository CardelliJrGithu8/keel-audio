#include <keel/base/thread.hpp>

#include <cstring>

#include <pthread.h>
#include <sched.h>
#include <time.h>
#include <unistd.h>

#if KEEL_OS_LINUX
#include <sys/syscall.h>
#endif

#if KEEL_OS_MACOS
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#endif

namespace keel::base {

namespace {

Status systemError(const char* message) noexcept { return baseError(BaseError::SystemCall, message); }

} // namespace

ThreadId currentThreadId() noexcept KEEL_RT {
    // gettid and pthread_threadid_np are bounded reads of thread state.
    KEEL_RT_UNSAFE_BEGIN
#if KEEL_OS_LINUX
    return static_cast<ThreadId>(syscall(SYS_gettid));
#else
    uint64_t tid = 0;
    pthread_threadid_np(nullptr, &tid);
    return tid;
#endif
    KEEL_RT_UNSAFE_END
}

Status setCurrentThreadName(const NonRealtime& /*nrt*/, const char* name) noexcept {
    if (name == nullptr) {
        return baseError(BaseError::InvalidArgument, "null thread name");
    }
#if KEEL_OS_LINUX
    char truncated[16];
    std::strncpy(truncated, name, sizeof(truncated) - 1);
    truncated[sizeof(truncated) - 1] = '\0';
    return pthread_setname_np(pthread_self(), truncated) == 0 ? Status::success()
                                                               : systemError("pthread_setname_np failed");
#else
    return pthread_setname_np(name) == 0 ? Status::success() : systemError("pthread_setname_np failed");
#endif
}

Status setCurrentThreadAffinity(const NonRealtime& /*nrt*/, uint64_t mask) noexcept {
    if (mask == 0) {
        return baseError(BaseError::InvalidArgument, "empty affinity mask");
    }
#if KEEL_OS_LINUX
    cpu_set_t set;
    CPU_ZERO(&set);
    for (unsigned i = 0; i < 64; ++i) {
        if ((mask >> i) & 1u) {
            CPU_SET(i, &set);
        }
    }
    return pthread_setaffinity_np(pthread_self(), sizeof(set), &set) == 0
               ? Status::success()
               : systemError("pthread_setaffinity_np failed");
#else
    return baseError(BaseError::Unsupported, "thread affinity is not supported on macOS");
#endif
}

Status setCurrentThreadPriority(const NonRealtime& /*nrt*/, ThreadPriority priority, PriorityState& state) noexcept {
    state = PriorityState{};
    sched_param saved{};
    int savedPolicy = 0;
    pthread_getschedparam(pthread_self(), &savedPolicy, &saved);
    state.savedPolicy = savedPolicy;
    state.savedPriority = saved.sched_priority;
    switch (priority) {
    case ThreadPriority::Normal:
        return Status::success();
    case ThreadPriority::High:
        return baseError(BaseError::Unsupported, "high priority is not implemented on POSIX yet");
    case ThreadPriority::BelowNormal:
        return baseError(BaseError::Unsupported, "below-normal priority is not implemented on POSIX yet");
    case ThreadPriority::Realtime: {
#if KEEL_OS_MACOS
        mach_timebase_info_data_t timebase{};
        mach_timebase_info(&timebase);
        const double nanosPerUnit = static_cast<double>(timebase.numer) / static_cast<double>(timebase.denom);
        const auto units = [nanosPerUnit](double nanos) { return static_cast<uint32_t>(nanos / nanosPerUnit); };
        thread_time_constraint_policy_data_t policy{};
        policy.period = units(1.333e6);      // 64 frames at 48 kHz
        policy.computation = units(0.333e6);
        policy.constraint = units(0.666e6);
        policy.preemptible = 1;
        const kern_return_t result =
            thread_policy_set(mach_thread_self(), THREAD_TIME_CONSTRAINT_POLICY,
                              reinterpret_cast<thread_policy_t>(&policy), THREAD_TIME_CONSTRAINT_POLICY_COUNT);
        return result == KERN_SUCCESS ? Status::success() : systemError("thread_policy_set failed");
#else
        sched_param param{};
        param.sched_priority = 70;
        const int result = pthread_setschedparam(pthread_self(), SCHED_FIFO, &param);
        return result == 0 ? Status::success() : systemError("pthread_setschedparam(SCHED_FIFO) failed");
#endif
    }
    }
    return baseError(BaseError::InvalidArgument, "unknown priority");
}

void restoreCurrentThreadPriority(PriorityState& state) noexcept {
    sched_param param{};
    param.sched_priority = state.savedPriority;
    pthread_setschedparam(pthread_self(), state.savedPolicy, &param);
}

uint64_t performanceCoreMask(const NonRealtime& /*nrt*/) noexcept {
    return 0; // no portable core-class query; macOS and Linux fill this in with their milestones
}

uint32_t hardwareThreadCount() noexcept {
    const long count = sysconf(_SC_NPROCESSORS_ONLN);
    return count <= 0 ? 1u : static_cast<uint32_t>(count);
}

void sleepMillis(const NonRealtime& /*nrt*/, uint32_t milliseconds) noexcept {
    timespec duration{};
    duration.tv_sec = static_cast<time_t>(milliseconds / 1000u);
    duration.tv_nsec = static_cast<long>(milliseconds % 1000u) * 1000000L;
    nanosleep(&duration, nullptr);
}

void yieldThread() noexcept KEEL_BLOCKING { sched_yield(); }

struct ThreadLaunch {
    static void* run(void* argument) noexcept {
        auto* thread = static_cast<Thread*>(argument);
        thread->id_.store(currentThreadId(), std::memory_order_release);
        const NonRealtime nrt;
        if (thread->name_[0] != '\0') {
            static_cast<void>(setCurrentThreadName(nrt, thread->name_));
        }
        PriorityState priorityState;
        thread->priorityStatus_ = setCurrentThreadPriority(nrt, thread->priority_, priorityState);
        thread->entry_(thread->context_);
        restoreCurrentThreadPriority(priorityState);
        return nullptr;
    }
};

Thread::~Thread() noexcept {
    KEEL_ASSERT(!joinable()); // threads must be joined before destruction
}

Status Thread::start(const NonRealtime& /*nrt*/, const char* name, ThreadEntry entry, void* context,
                     ThreadPriority priority) noexcept {
    if (joinable()) {
        return baseError(BaseError::Busy, "thread already running");
    }
    if (entry == nullptr) {
        return baseError(BaseError::InvalidArgument, "null thread entry");
    }
    entry_ = entry;
    context_ = context;
    priority_ = priority;
    name_[0] = '\0';
    if (name != nullptr) {
        std::strncpy(name_, name, sizeof(name_) - 1);
        name_[sizeof(name_) - 1] = '\0';
    }
    pthread_t handle{};
    if (pthread_create(&handle, nullptr, &ThreadLaunch::run, this) != 0) {
        return systemError("pthread_create failed");
    }
    static_assert(sizeof(pthread_t) <= sizeof(void*), "pthread_t must fit in a pointer");
    handle_ = reinterpret_cast<void*>(handle);
    return Status::success();
}

void Thread::join(const NonRealtime& /*nrt*/) noexcept {
    if (handle_ == nullptr) {
        return;
    }
    pthread_join(reinterpret_cast<pthread_t>(handle_), nullptr);
    handle_ = nullptr;
}

} // namespace keel::base
