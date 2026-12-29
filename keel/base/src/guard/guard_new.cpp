// Replacement of every replaceable global allocation function (RS-8, layer L4), and on Windows the
// interposition of the lock and wait entry points this module imports (at the end of the file).
// Compiled only into executables and bundles built in the Guarded configuration; never into
// libraries. Each entry point asks the RT guard whether the calling thread is realtime.

#include <keel/base/rt_guard.hpp>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>

#if KEEL_OS_WINDOWS
#include <malloc.h>
#include <windows.h>
#endif

namespace {

using keel::base::guard::check;
using keel::base::guard::Violation;

void* rawAllocate(std::size_t bytes) noexcept {
    return std::malloc(bytes == 0 ? 1 : bytes);
}

void* rawAllocateAligned(std::size_t bytes, std::size_t alignment) noexcept {
    if (bytes == 0) {
        bytes = 1;
    }
#if KEEL_OS_WINDOWS
    return _aligned_malloc(bytes, alignment);
#else
    if (alignment < sizeof(void*)) {
        alignment = sizeof(void*);
    }
    void* pointer = nullptr;
    if (posix_memalign(&pointer, alignment, bytes) != 0) {
        return nullptr;
    }
    return pointer;
#endif
}

void rawFree(void* pointer) noexcept { std::free(pointer); }

void rawFreeAligned(void* pointer) noexcept {
#if KEEL_OS_WINDOWS
    _aligned_free(pointer);
#else
    std::free(pointer);
#endif
}

[[noreturn]] void outOfMemory() noexcept {
    // Keel builds without exceptions; allocation failure terminates.
    std::abort();
}

} // namespace

// --- non-aligned ---------------------------------------------------------------------------------

void* operator new(std::size_t bytes) {
    keel::base::guard::noteAllocation(bytes);
    check(Violation::Allocation);
    void* pointer = rawAllocate(bytes);
    if (pointer == nullptr) {
        outOfMemory();
    }
    return pointer;
}

void* operator new[](std::size_t bytes) {
    keel::base::guard::noteAllocation(bytes);
    check(Violation::Allocation);
    void* pointer = rawAllocate(bytes);
    if (pointer == nullptr) {
        outOfMemory();
    }
    return pointer;
}

void* operator new(std::size_t bytes, const std::nothrow_t&) noexcept {
    keel::base::guard::noteAllocation(bytes);
    check(Violation::Allocation);
    return rawAllocate(bytes);
}

void* operator new[](std::size_t bytes, const std::nothrow_t&) noexcept {
    keel::base::guard::noteAllocation(bytes);
    check(Violation::Allocation);
    return rawAllocate(bytes);
}

void operator delete(void* pointer) noexcept {
    check(Violation::Deallocation);
    rawFree(pointer);
}

void operator delete[](void* pointer) noexcept {
    check(Violation::Deallocation);
    rawFree(pointer);
}

void operator delete(void* pointer, std::size_t) noexcept {
    check(Violation::Deallocation);
    rawFree(pointer);
}

void operator delete[](void* pointer, std::size_t) noexcept {
    check(Violation::Deallocation);
    rawFree(pointer);
}

void operator delete(void* pointer, const std::nothrow_t&) noexcept {
    check(Violation::Deallocation);
    rawFree(pointer);
}

void operator delete[](void* pointer, const std::nothrow_t&) noexcept {
    check(Violation::Deallocation);
    rawFree(pointer);
}

// --- aligned -------------------------------------------------------------------------------------

void* operator new(std::size_t bytes, std::align_val_t alignment) {
    keel::base::guard::noteAllocation(bytes);
    check(Violation::Allocation);
    void* pointer = rawAllocateAligned(bytes, static_cast<std::size_t>(alignment));
    if (pointer == nullptr) {
        outOfMemory();
    }
    return pointer;
}

void* operator new[](std::size_t bytes, std::align_val_t alignment) {
    keel::base::guard::noteAllocation(bytes);
    check(Violation::Allocation);
    void* pointer = rawAllocateAligned(bytes, static_cast<std::size_t>(alignment));
    if (pointer == nullptr) {
        outOfMemory();
    }
    return pointer;
}

void* operator new(std::size_t bytes, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    keel::base::guard::noteAllocation(bytes);
    check(Violation::Allocation);
    return rawAllocateAligned(bytes, static_cast<std::size_t>(alignment));
}

void* operator new[](std::size_t bytes, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    keel::base::guard::noteAllocation(bytes);
    check(Violation::Allocation);
    return rawAllocateAligned(bytes, static_cast<std::size_t>(alignment));
}

void operator delete(void* pointer, std::align_val_t) noexcept {
    check(Violation::Deallocation);
    rawFreeAligned(pointer);
}

void operator delete[](void* pointer, std::align_val_t) noexcept {
    check(Violation::Deallocation);
    rawFreeAligned(pointer);
}

void operator delete(void* pointer, std::size_t, std::align_val_t) noexcept {
    check(Violation::Deallocation);
    rawFreeAligned(pointer);
}

void operator delete[](void* pointer, std::size_t, std::align_val_t) noexcept {
    check(Violation::Deallocation);
    rawFreeAligned(pointer);
}

void operator delete(void* pointer, std::align_val_t, const std::nothrow_t&) noexcept {
    check(Violation::Deallocation);
    rawFreeAligned(pointer);
}

void operator delete[](void* pointer, std::align_val_t, const std::nothrow_t&) noexcept {
    check(Violation::Deallocation);
    rawFreeAligned(pointer);
}

#if KEEL_OS_WINDOWS
// --- locks and waits (Windows) -------------------------------------------------------------------
//
// The language lets a program replace its allocation functions; it offers nothing of the kind for
// a lock, so until 2026-09-30 the guard saw a lock only when it went through keel::base::Mutex, and
// a raw std::mutex in a realtime path passed every Guarded leg unreported (the parameter-path
// review of that date). On Windows every call this module makes into another module goes through
// its import table, so at start-up the guard points the table's entries for the lock and wait
// functions at wrappers that ask the guard first and then call the original:
//   - the C++ runtime's, which std::mutex and its kin, std::shared_mutex and std::condition_variable
//     call (_Mtx_lock, _Smtx_lock_*, _Cnd_wait, _Cnd_timedwait_for_unchecked), wherever they are
//     linked from; a trylock never waits and is left alone;
//   - the system's, for code that calls them directly or a runtime linked statically into this
//     module calls (critical sections, SRW locks, condition variables, waits on handles, sleeps).
// A lock is reported as Violation::Lock, a wait or sleep as Violation::Blocking. Only this module's
// own calls are seen: a lock taken inside another DLL on its own behalf is that DLL's business,
// and the guard's own reporting runs with reports suppressed (check() raises the allowance).
// keel::base::Mutex and ConditionVariable report themselves and suppress the interposed report, so
// each still counts once in every configuration.

namespace {

using MtxLock = int(__cdecl*)(void*);
using CndWait = int(__cdecl*)(void*, void*);
using CndTimedWait = int(__stdcall*)(void*, void*, unsigned int);
using SmtxLock = void(__cdecl*)(void*);
using EnterSection = void(WINAPI*)(LPCRITICAL_SECTION);
using AcquireSrw = void(WINAPI*)(PSRWLOCK);
using SleepOnSection = BOOL(WINAPI*)(PCONDITION_VARIABLE, PCRITICAL_SECTION, DWORD);
using SleepOnSrw = BOOL(WINAPI*)(PCONDITION_VARIABLE, PSRWLOCK, DWORD, ULONG);
using WaitOne = DWORD(WINAPI*)(HANDLE, DWORD);
using WaitOneEx = DWORD(WINAPI*)(HANDLE, DWORD, BOOL);
using WaitMany = DWORD(WINAPI*)(DWORD, const HANDLE*, BOOL, DWORD);
using WaitManyEx = DWORD(WINAPI*)(DWORD, const HANDLE*, BOOL, DWORD, BOOL);
using SleepFor = void(WINAPI*)(DWORD);
using SleepForEx = DWORD(WINAPI*)(DWORD, BOOL);

MtxLock gMtxLock = nullptr;
CndWait gCndWait = nullptr;
CndTimedWait gCndTimedWait = nullptr;
SmtxLock gSmtxLockExclusive = nullptr;
SmtxLock gSmtxLockShared = nullptr;
EnterSection gEnterSection = nullptr;
AcquireSrw gAcquireExclusive = nullptr;
AcquireSrw gAcquireShared = nullptr;
SleepOnSection gSleepOnSection = nullptr;
SleepOnSrw gSleepOnSrw = nullptr;
WaitOne gWaitOne = nullptr;
WaitOneEx gWaitOneEx = nullptr;
WaitMany gWaitMany = nullptr;
WaitManyEx gWaitManyEx = nullptr;
SleepFor gSleep = nullptr;
SleepForEx gSleepEx = nullptr;

int __cdecl guardedMtxLock(void* mutex) {
    check(Violation::Lock);
    return gMtxLock(mutex);
}
int __cdecl guardedCndWait(void* condition, void* mutex) {
    check(Violation::Blocking);
    return gCndWait(condition, mutex);
}
int __stdcall guardedCndTimedWait(void* condition, void* mutex, unsigned int milliseconds) {
    check(Violation::Blocking);
    return gCndTimedWait(condition, mutex, milliseconds);
}
void __cdecl guardedSmtxLockExclusive(void* lock) {
    check(Violation::Lock);
    gSmtxLockExclusive(lock);
}
void __cdecl guardedSmtxLockShared(void* lock) {
    check(Violation::Lock);
    gSmtxLockShared(lock);
}
void WINAPI guardedEnterSection(LPCRITICAL_SECTION section) {
    check(Violation::Lock);
    gEnterSection(section);
}
void WINAPI guardedAcquireExclusive(PSRWLOCK lock) {
    check(Violation::Lock);
    gAcquireExclusive(lock);
}
void WINAPI guardedAcquireShared(PSRWLOCK lock) {
    check(Violation::Lock);
    gAcquireShared(lock);
}
BOOL WINAPI guardedSleepOnSection(PCONDITION_VARIABLE condition, PCRITICAL_SECTION section, DWORD milliseconds) {
    check(Violation::Blocking);
    return gSleepOnSection(condition, section, milliseconds);
}
BOOL WINAPI guardedSleepOnSrw(PCONDITION_VARIABLE condition, PSRWLOCK lock, DWORD milliseconds, ULONG flags) {
    check(Violation::Blocking);
    return gSleepOnSrw(condition, lock, milliseconds, flags);
}
DWORD WINAPI guardedWaitOne(HANDLE handle, DWORD milliseconds) {
    check(Violation::Blocking);
    return gWaitOne(handle, milliseconds);
}
DWORD WINAPI guardedWaitOneEx(HANDLE handle, DWORD milliseconds, BOOL alertable) {
    check(Violation::Blocking);
    return gWaitOneEx(handle, milliseconds, alertable);
}
DWORD WINAPI guardedWaitMany(DWORD count, const HANDLE* handles, BOOL all, DWORD milliseconds) {
    check(Violation::Blocking);
    return gWaitMany(count, handles, all, milliseconds);
}
DWORD WINAPI guardedWaitManyEx(DWORD count, const HANDLE* handles, BOOL all, DWORD milliseconds, BOOL alertable) {
    check(Violation::Blocking);
    return gWaitManyEx(count, handles, all, milliseconds, alertable);
}
void WINAPI guardedSleep(DWORD milliseconds) {
    check(Violation::Blocking);
    gSleep(milliseconds);
}
DWORD WINAPI guardedSleepEx(DWORD milliseconds, BOOL alertable) {
    check(Violation::Blocking);
    return gSleepEx(milliseconds, alertable);
}

/// Points every entry of this module's import table that names `function`, from whichever module
/// it is imported, at `replacement`, and stores what it held in `original` first (never null after a
/// patch: the wrappers can always forward). Static initialisation, before any other thread runs
/// this module's code.
template <class Fn>
void interpose(HMODULE module, const char* function, Fn replacement, Fn& original) noexcept {
    auto* base = reinterpret_cast<std::uint8_t*>(module);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        return;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    const IMAGE_DATA_DIRECTORY& imports = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (imports.VirtualAddress == 0) {
        return;
    }
    for (auto* entry = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + imports.VirtualAddress); entry->Name != 0;
         ++entry) {
        if (entry->OriginalFirstThunk == 0) {
            continue; // no names to match by
        }
        const auto* names = reinterpret_cast<const IMAGE_THUNK_DATA*>(base + entry->OriginalFirstThunk);
        auto* slots = reinterpret_cast<IMAGE_THUNK_DATA*>(base + entry->FirstThunk);
        for (; names->u1.AddressOfData != 0; ++names, ++slots) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) {
                continue;
            }
            const auto* named = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
            if (std::strcmp(reinterpret_cast<const char*>(named->Name), function) != 0) {
                continue;
            }
            if (original == nullptr) {
                original = reinterpret_cast<Fn>(slots->u1.Function);
            }
            DWORD protection = 0;
            if (VirtualProtect(&slots->u1.Function, sizeof(slots->u1.Function), PAGE_READWRITE, &protection) == 0) {
                continue;
            }
            slots->u1.Function = reinterpret_cast<ULONG_PTR>(replacement);
            static_cast<void>(VirtualProtect(&slots->u1.Function, sizeof(slots->u1.Function), protection, &protection));
        }
    }
}

struct LockInterposition {
    LockInterposition() noexcept {
        HMODULE module = nullptr;
        // This module, executable or bundle: the one this file was compiled into.
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(&gMtxLock), &module) == 0) {
            return;
        }
        interpose(module, "_Mtx_lock", &guardedMtxLock, gMtxLock);
        interpose(module, "_Cnd_wait", &guardedCndWait, gCndWait);
        interpose(module, "_Cnd_timedwait_for_unchecked", &guardedCndTimedWait, gCndTimedWait);
        interpose(module, "_Smtx_lock_exclusive", &guardedSmtxLockExclusive, gSmtxLockExclusive);
        interpose(module, "_Smtx_lock_shared", &guardedSmtxLockShared, gSmtxLockShared);
        interpose(module, "EnterCriticalSection", &guardedEnterSection, gEnterSection);
        interpose(module, "AcquireSRWLockExclusive", &guardedAcquireExclusive, gAcquireExclusive);
        interpose(module, "AcquireSRWLockShared", &guardedAcquireShared, gAcquireShared);
        interpose(module, "SleepConditionVariableCS", &guardedSleepOnSection, gSleepOnSection);
        interpose(module, "SleepConditionVariableSRW", &guardedSleepOnSrw, gSleepOnSrw);
        interpose(module, "WaitForSingleObject", &guardedWaitOne, gWaitOne);
        interpose(module, "WaitForSingleObjectEx", &guardedWaitOneEx, gWaitOneEx);
        interpose(module, "WaitForMultipleObjects", &guardedWaitMany, gWaitMany);
        interpose(module, "WaitForMultipleObjectsEx", &guardedWaitManyEx, gWaitManyEx);
        interpose(module, "Sleep", &guardedSleep, gSleep);
        interpose(module, "SleepEx", &guardedSleepEx, gSleepEx);
    }
};

const LockInterposition gLockInterposition;

} // namespace
#endif
