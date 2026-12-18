#include "main_thread.hpp"

#include <keel/base/mutex.hpp>
#include <keel/base/platform.hpp>

#include <algorithm>
#include <vector>

#if KEEL_OS_WINDOWS
#include <windows.h>
#endif

namespace keel::formats::vst3::detail {

#if KEEL_OS_WINDOWS

namespace {

constexpr UINT kTickMilliseconds = 33;

struct Attached {
    DWORD thread;
    MainThreadClient* client;
};

struct Timer {
    DWORD thread;
    UINT_PTR id;
    bool orphaned; ///< its last client detached on another thread; it kills itself at its next tick
};

struct Registry {
    base::Mutex mutex;
    std::vector<Attached> clients;
    std::vector<Timer> timers;
};

Registry& registry() {
    static Registry instance;
    return instance;
}

[[nodiscard]] bool attached(const Registry& r, const MainThreadClient* client, DWORD thread) noexcept {
    return std::any_of(r.clients.begin(), r.clients.end(), [&](const Attached& a) { return a.client == client && a.thread == thread; });
}

void CALLBACK tick(HWND, UINT, UINT_PTR id, DWORD) {
    Registry& r = registry();
    const DWORD thread = GetCurrentThreadId();
    std::vector<MainThreadClient*> due;
    {
        base::LockGuard lock(r.mutex);
        const auto timer = std::find_if(r.timers.begin(), r.timers.end(), [&](const Timer& t) { return t.id == id && t.thread == thread; });
        if (timer == r.timers.end()) {
            return; // a tick already posted when the timer was killed
        }
        if (timer->orphaned) {
            KillTimer(nullptr, id);
            r.timers.erase(timer);
            return;
        }
        for (const Attached& a : r.clients) {
            if (a.thread == thread) {
                due.push_back(a.client);
            }
        }
    }
    // Each client without the lock held, and only if it is still attached when its turn comes: the
    // work of one may make the host terminate another, on this thread, from inside the call.
    for (MainThreadClient* client : due) {
        {
            base::LockGuard lock(r.mutex);
            if (!attached(r, client, thread)) {
                continue;
            }
        }
        client->serviceMainThread();
    }
}

} // namespace

void attachMainThread(MainThreadClient& client) noexcept {
    Registry& r = registry();
    const DWORD thread = GetCurrentThreadId();
    base::LockGuard lock(r.mutex);
    if (attached(r, &client, thread)) {
        return;
    }
    r.clients.push_back(Attached{thread, &client});
    const auto timer = std::find_if(r.timers.begin(), r.timers.end(), [&](const Timer& t) { return t.thread == thread; });
    if (timer != r.timers.end()) {
        timer->orphaned = false; // a timer about to kill itself serves the new client instead
        return;
    }
    const UINT_PTR id = SetTimer(nullptr, 0, kTickMilliseconds, &tick);
    if (id != 0) {
        r.timers.push_back(Timer{thread, id, false});
    }
}

void detachMainThread(MainThreadClient& client) noexcept {
    Registry& r = registry();
    base::LockGuard lock(r.mutex);
    const auto found = std::find_if(r.clients.begin(), r.clients.end(), [&](const Attached& a) { return a.client == &client; });
    if (found == r.clients.end()) {
        return;
    }
    const DWORD thread = found->thread;
    r.clients.erase(found);
    if (std::any_of(r.clients.begin(), r.clients.end(), [&](const Attached& a) { return a.thread == thread; })) {
        return;
    }
    const auto timer = std::find_if(r.timers.begin(), r.timers.end(), [&](const Timer& t) { return t.thread == thread; });
    if (timer == r.timers.end()) {
        return;
    }
    if (thread == GetCurrentThreadId()) {
        KillTimer(nullptr, timer->id);
        r.timers.erase(timer);
        return;
    }
    // Terminated on another thread than it was initialised on. A thread timer can be killed only on
    // its own thread, so this one kills itself at its next tick; until then its procedure must stay
    // mapped, so the module is pinned for the life of the process.
    timer->orphaned = true;
    HMODULE module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, reinterpret_cast<LPCWSTR>(&tick), &module);
}

unsigned attachedOnThisThread() noexcept {
    Registry& r = registry();
    const DWORD thread = GetCurrentThreadId();
    base::LockGuard lock(r.mutex);
    return static_cast<unsigned>(std::count_if(r.clients.begin(), r.clients.end(), [&](const Attached& a) { return a.thread == thread; }));
}

bool tickingOnThisThread() noexcept {
    Registry& r = registry();
    const DWORD thread = GetCurrentThreadId();
    base::LockGuard lock(r.mutex);
    return std::any_of(r.timers.begin(), r.timers.end(), [&](const Timer& t) { return t.thread == thread && !t.orphaned; });
}

#else

void attachMainThread(MainThreadClient&) noexcept {}
void detachMainThread(MainThreadClient&) noexcept {}
unsigned attachedOnThisThread() noexcept { return 0; }
bool tickingOnThisThread() noexcept { return false; }

#endif

} // namespace keel::formats::vst3::detail
