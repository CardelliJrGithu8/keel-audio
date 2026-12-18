#pragma once

// VST3 gives a plug-in no main-thread callback of its own. restartComponent and IComponentHandler's
// edits belong on the host's UI thread, and until 2026-09-24 nothing of Keel's ran there unless an
// editor was open: a latency a model reported (Spectral Scrambler's automated LIVE switch) and a
// program change the host automated both waited for an editor that might never open.
//
// So every plug-in object attaches here from initialize(), which a host calls on its UI thread, and
// detaches from terminate(). On Windows one thread timer per such thread services each attached object
// about thirty times a second while the thread pumps messages - which a host's UI thread does - and is
// killed on that thread when its last object detaches. A host that terminates on another thread than
// it initialised on, which VST3 does not allow, cannot kill a timer from there: the timer is left to
// kill itself at its next tick, and the module is pinned so that its code is still mapped when it does.
// On other platforms nothing is attached yet; a host there reaches the same work through
// pumpMainThread().

namespace keel::formats::vst3::detail {

class MainThreadClient {
public:
    /// The client's main-thread work; called on the thread it attached on, with no lock of this
    /// file's held, so a host may terminate plug-ins from inside it.
    virtual void serviceMainThread() noexcept = 0;

protected:
    MainThreadClient() = default;
    ~MainThreadClient() = default;
    MainThreadClient(const MainThreadClient&) = default;
    MainThreadClient& operator=(const MainThreadClient&) = default;
};

/// Services `client` from the calling thread's message loop until it detaches.
void attachMainThread(MainThreadClient& client) noexcept;
/// Stops servicing `client`; after it returns the client is not called again. Safe for a client that
/// never attached.
void detachMainThread(MainThreadClient& client) noexcept;
/// How many clients are attached on the calling thread, and whether that thread has a live timer.
/// For tests.
[[nodiscard]] unsigned attachedOnThisThread() noexcept;
[[nodiscard]] bool tickingOnThisThread() noexcept;

} // namespace keel::formats::vst3::detail
