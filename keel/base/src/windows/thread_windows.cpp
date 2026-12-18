#include <keel/base/thread.hpp>

#include <vector>

#include <cstring>

#include <windows.h>

#include <avrt.h>
#include <process.h>

namespace keel::base {

namespace {

Status systemError(const char* message) noexcept { return baseError(BaseError::SystemCall, message); }

} // namespace

ThreadId currentThreadId() noexcept KEEL_RT {
    // GetCurrentThreadId reads the thread environment block; bounded and allocation-free.
    KEEL_RT_UNSAFE_BEGIN
    return static_cast<ThreadId>(GetCurrentThreadId());
    KEEL_RT_UNSAFE_END
}

Status setCurrentThreadName(const NonRealtime& /*nrt*/, const char* name) noexcept {
    if (name == nullptr) {
        return baseError(BaseError::InvalidArgument, "null thread name");
    }
    wchar_t wide[128];
    const int converted = MultiByteToWideChar(CP_UTF8, 0, name, -1, wide, 128);
    if (converted <= 0) {
        return baseError(BaseError::InvalidArgument, "thread name is not valid UTF-8 or too long");
    }
    const HRESULT result = SetThreadDescription(GetCurrentThread(), wide);
    return SUCCEEDED(result) ? Status::success() : systemError("SetThreadDescription failed");
}

Status setCurrentThreadAffinity(const NonRealtime& /*nrt*/, uint64_t mask) noexcept {
    if (mask == 0) {
        return baseError(BaseError::InvalidArgument, "empty affinity mask");
    }
    if (SetThreadAffinityMask(GetCurrentThread(), static_cast<DWORD_PTR>(mask)) == 0) {
        return systemError("SetThreadAffinityMask failed");
    }
    return Status::success();
}

Status setCurrentThreadPriority(const NonRealtime& /*nrt*/, ThreadPriority priority, PriorityState& state) noexcept {
    state = PriorityState{};
    state.savedPriority = GetThreadPriority(GetCurrentThread());
    switch (priority) {
    case ThreadPriority::Normal:
        return SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL) != 0
                   ? Status::success()
                   : systemError("SetThreadPriority failed");
    case ThreadPriority::High:
        return SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST) != 0
                   ? Status::success()
                   : systemError("SetThreadPriority failed");
    case ThreadPriority::BelowNormal:
        // A priority level, not THREAD_MODE_BACKGROUND_BEGIN: background mode also lowers the
        // thread's I/O and memory priority, which would starve the file loading a job does.
        return SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL) != 0
                   ? Status::success()
                   : systemError("SetThreadPriority failed");
    case ThreadPriority::Realtime: {
        DWORD taskIndex = 0;
        HANDLE task = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
        if (task == nullptr) {
            return systemError("AvSetMmThreadCharacteristics failed");
        }
        state.opaque = task;
        if (SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL) == 0) {
            return systemError("SetThreadPriority(TIME_CRITICAL) failed");
        }
        return Status::success();
    }
    }
    return baseError(BaseError::InvalidArgument, "unknown priority");
}

void restoreCurrentThreadPriority(PriorityState& state) noexcept {
    if (state.opaque != nullptr) {
        AvRevertMmThreadCharacteristics(static_cast<HANDLE>(state.opaque));
        state.opaque = nullptr;
    }
    SetThreadPriority(GetCurrentThread(), state.savedPriority);
}

uint64_t performanceCoreMask(const NonRealtime& /*nrt*/) noexcept {
    DWORD length = 0;
    if (GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &length) != 0 ||
        GetLastError() != ERROR_INSUFFICIENT_BUFFER || length == 0) {
        return 0;
    }
    std::vector<unsigned char> buffer(length);
    auto* records = reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.data());
    if (GetLogicalProcessorInformationEx(RelationProcessorCore, records, &length) == 0) {
        return 0;
    }
    // EfficiencyClass: higher is more performant; the mask keeps the highest class seen.
    BYTE best = 0;
    uint64_t mask = 0;
    for (DWORD offset = 0; offset + sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX) <= length;) {
        const auto* record = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.data() + offset);
        if (record->Size == 0) {
            break;
        }
        if (record->Relationship == RelationProcessorCore) {
            const BYTE efficiency = record->Processor.EfficiencyClass;
            for (WORD g = 0; g < record->Processor.GroupCount; ++g) {
                const GROUP_AFFINITY& affinity = record->Processor.GroupMask[g];
                if (affinity.Group != 0) {
                    continue;
                }
                if (efficiency > best) {
                    best = efficiency;
                    mask = 0;
                }
                if (efficiency == best) {
                    mask |= static_cast<uint64_t>(affinity.Mask);
                }
            }
        }
        offset += record->Size;
    }
    return mask;
}

uint32_t hardwareThreadCount() noexcept {
    const DWORD count = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    return count == 0 ? 1u : static_cast<uint32_t>(count);
}

void sleepMillis(const NonRealtime& /*nrt*/, uint32_t milliseconds) noexcept { Sleep(milliseconds); }

void yieldThread() noexcept KEEL_BLOCKING { SwitchToThread(); }

struct ThreadLaunch {
    static unsigned __stdcall run(void* argument) noexcept {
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
        return 0;
    }
};

Thread::~Thread() noexcept {
    KEEL_ASSERT(!joinable()); // threads must be joined before destruction
    if (handle_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(handle_));
    }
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
    unsigned threadId = 0;
    const uintptr_t handle = _beginthreadex(nullptr, 0, &ThreadLaunch::run, this, 0, &threadId);
    if (handle == 0) {
        return systemError("_beginthreadex failed");
    }
    handle_ = reinterpret_cast<void*>(handle);
    return Status::success();
}

void Thread::join(const NonRealtime& /*nrt*/) noexcept {
    if (handle_ == nullptr) {
        return;
    }
    WaitForSingleObject(static_cast<HANDLE>(handle_), INFINITE);
    CloseHandle(static_cast<HANDLE>(handle_));
    handle_ = nullptr;
}

} // namespace keel::base
