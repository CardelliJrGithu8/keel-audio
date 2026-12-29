// keel-vst3-editor-probe: opens a built VST3 bundle's editor the way a DAW does.
//
// Why this exists. On 2026-09-17 Ableton Live 12 refused to open Keel Reference Chain's editor while
// the VST3 SDK validator passed all 47 of its tests against the same bundle, because the validator
// never calls createView or attached. Nothing in this repository loaded a bundle as a DLL and opened
// its editor, so the failure had nowhere to show up before a person met it in a DAW
// (docs/hosts/README.md).
//
// What it does, per bundle, in one process, in the order a host does it: LoadLibrary, InitDll,
// GetPluginFactory, createInstance(IComponent), initialize, queryInterface(IEditController),
// createView(kEditor), isPlatformTypeSupported, getSize, then attached() to a real parent HWND.
//
// Given several bundles it keeps them all loaded and attached at once, which is a host's normal
// state and which one process with one copy of the code never reproduces. After attaching it reports
// which loaded module owns each editor window's class procedure, and --unload-first then
// unloads the first bundle and re-attaches the rest, which is what a host's scan does. Last, once
// every bundle has been released, finalized (ExitDll) and freed, it checks that each module has left
// the process: no thread the C runtime started in a bundle survived ExitDll and FreeLibrary. A thread
// joined only in ExitDll passes, since the probe calls ExitDll as a well-behaved host does (see the
// end of wmain for that and for what else the check cannot see).
//
// Not shipped: a diagnostic, built only with the tests (docs/TESTING.md).

#include <pluginterfaces/base/funknown.h>
#include <pluginterfaces/base/ipluginbase.h>
#include <pluginterfaces/gui/iplugview.h>
#include <pluginterfaces/vst/ivstcomponent.h>
#include <pluginterfaces/vst/ivsteditcontroller.h>
#include <pluginterfaces/vst/ivsthostapplication.h>

#include <bit>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include <windows.h>

// The SDK keeps its interface identifiers in a helper library Keel does not use (ADR-0010), so the
// interfaces this probe names by `iid` are defined here, as formats/vst3/src/iids.cpp does for the
// adapter. Only the ones this file needs: a second definition of any of them would not link.
namespace Steinberg {
namespace Vst {
DEF_CLASS_IID(IComponent)
DEF_CLASS_IID(IEditController)
DEF_CLASS_IID(IHostApplication)
} // namespace Vst
} // namespace Steinberg

namespace St = Steinberg;
namespace Vst = Steinberg::Vst;

namespace {

int failures = 0;

void report(bool ok, const std::string& what) {
    std::printf("[ %s ] %s\n", ok ? " ok " : "FAIL", what.c_str());
    std::fflush(stdout);
    if (!ok) {
        ++failures;
    }
}

/// Unbuffered, and printed before the call rather than after it: this probe exists to find out
/// where a host's editor path dies, and a buffered line is the line lost to the crash it describes.
void step(const std::string& what) {
    std::printf("  ...    %s\n", what.c_str());
    std::fflush(stdout);
}

/// The least a host has to be for IComponent::initialize to accept it. Keel's adapter asks nothing
/// of it, but a plug-in is entitled to query IHostApplication, so it is answered honestly.
class HostApplication final : public Vst::IHostApplication {
public:
    St::tresult PLUGIN_API queryInterface(const St::TUID requested, void** obj) override {
        if (std::memcmp(requested, Vst::IHostApplication::iid, sizeof(St::TUID)) == 0 ||
            std::memcmp(requested, St::FUnknown::iid, sizeof(St::TUID)) == 0) {
            *obj = static_cast<Vst::IHostApplication*>(this);
            addRef();
            return St::kResultOk;
        }
        *obj = nullptr;
        return St::kNoInterface;
    }
    St::uint32 PLUGIN_API addRef() override { return 1; }
    St::uint32 PLUGIN_API release() override { return 1; }

    St::tresult PLUGIN_API getName(Vst::String128 name) override {
        const wchar_t text[] = L"keel-vst3-editor-probe";
        for (std::size_t i = 0; i < sizeof(text) / sizeof(text[0]) && i < 128; ++i) {
            name[i] = static_cast<St::Vst::TChar>(text[i]);
        }
        return St::kResultOk;
    }
    St::tresult PLUGIN_API createInstance(St::TUID, St::TUID, void**) override { return St::kNotImplemented; }
};

/// A host's plug-in window: the frame the view is attached into. Nothing is drawn into it; the
/// plug-in creates its own child.
HWND createHostFrame(int width, int height) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"KeelEditorProbeFrame";
        RegisterClassExW(&wc);
        registered = true;
    }
    return CreateWindowExW(0, L"KeelEditorProbeFrame", L"keel editor probe", WS_OVERLAPPEDWINDOW, 0, 0, width, height,
                           nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
}

void pump(int milliseconds) {
    const DWORD until = GetTickCount() + static_cast<DWORD>(milliseconds);
    MSG message{};
    while (GetTickCount() < until) {
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        Sleep(1);
    }
}

std::string narrow(std::wstring_view text) {
    if (text.empty()) {
        return {};
    }
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr,
                                          nullptr);
    std::string out(static_cast<std::size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), bytes, nullptr, nullptr);
    return out;
}

} // namespace

namespace {

/// One bundle, held open the way a host holds it: module, factory, plug-in object, view and the
/// frame it is attached into, all alive together.
struct Loaded {
    using Initialize = bool (*)();
    using Finalize = bool (*)();
    using GetFactory = St::IPluginFactory*(PLUGIN_API*)();

    std::filesystem::path path;
    std::string name;
    HMODULE module = nullptr;
    Finalize finalize = nullptr;
    St::IPluginFactory* factory = nullptr;
    St::FUnknown* object = nullptr;
    Vst::IComponent* component = nullptr;
    Vst::IEditController* controller = nullptr;
    St::IPlugView* view = nullptr;
    HWND frame = nullptr;
    bool attached = false;

    [[nodiscard]] bool contains(const void* address) const noexcept {
        HMODULE owner = nullptr;
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(address), &owner) == 0) {
            return false;
        }
        return owner == module;
    }

    void detach() {
        if (view != nullptr && attached) {
            view->removed();
            attached = false;
        }
        if (frame != nullptr) {
            DestroyWindow(frame);
            frame = nullptr;
        }
    }

    void close() {
        detach();
        if (view != nullptr) {
            view->release();
            view = nullptr;
        }
        if (controller != nullptr) {
            controller->release();
            controller = nullptr;
        }
        if (component != nullptr) {
            component->terminate();
            component->release();
            component = nullptr;
        }
        if (object != nullptr) {
            object->release();
            object = nullptr;
        }
        if (factory != nullptr) {
            factory->release();
            factory = nullptr;
        }
        if (finalize != nullptr) {
            finalize();
            finalize = nullptr;
        }
        if (module != nullptr) {
            FreeLibrary(module);
            module = nullptr;
        }
    }
};

/// Every plug-in's editor window must run its own bundle's code.
///
/// Keel links statically, so each bundle in a host's process carries its own copy of the Win32
/// backend. A window runs the window procedure of the class it was created from, so if two bundles
/// share one class registration, one of them is executing the other's code - and when the host
/// unloads that other bundle, as it does after scanning, the surviving windows call into freed
/// memory. This is the invariant that catches it, and it holds however the class is named.
///
/// It checks by module range, so it cannot see the other way a class goes wrong: one left by a bundle
/// unloaded earlier, found by a bundle later loaded at the same base under the same name. That class's
/// procedure address lies inside the new module, where it is some unrelated code, and passes this
/// check. The window's registration compares the procedure itself for that (win32_window.cpp), and
/// this probe never loads a bundle after an unload.
void checkWindowOwnership(const std::vector<Loaded*>& loaded) {
    for (const Loaded* plugin : loaded) {
        if (plugin->frame == nullptr || !plugin->attached) {
            continue;
        }
        const HWND child = GetWindow(plugin->frame, GW_CHILD);
        if (child == nullptr) {
            report(false, plugin->name + ": attached but has no window to own");
            continue;
        }
        wchar_t name[256] = {};
        GetClassNameW(child, name, static_cast<int>(std::size(name)));
        const void* proc = std::bit_cast<const void*>(GetClassLongPtrW(child, GCLP_WNDPROC));
        if (plugin->contains(proc)) {
            report(true, plugin->name + ": its editor window runs its own module's code (class " + narrow(name) + ")");
            continue;
        }
        std::string owner = "no currently loaded module - the class outlived the bundle that registered it";
        for (const Loaded* other : loaded) {
            if (other != plugin && other->module != nullptr && other->contains(proc)) {
                owner = other->name;
                break;
            }
        }
        report(false, plugin->name + ": its editor window runs code belonging to " + owner + " (class " +
                          narrow(name) + ")");
    }
}

} // namespace

namespace {

HostApplication hostApplication;

/// Everything up to the editor: the sequence a host performs before it has a window to show.
bool open(Loaded& plugin) {
    plugin.module = LoadLibraryExW(plugin.path.c_str(), nullptr,
                                   LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (plugin.module == nullptr) {
        report(false, plugin.name + ": LoadLibrary failed, error " + std::to_string(GetLastError()));
        return false;
    }
    const auto initialize = std::bit_cast<Loaded::Initialize>(GetProcAddress(plugin.module, "InitDll"));
    plugin.finalize = std::bit_cast<Loaded::Finalize>(GetProcAddress(plugin.module, "ExitDll"));
    const auto getFactory = std::bit_cast<Loaded::GetFactory>(GetProcAddress(plugin.module, "GetPluginFactory"));
    if (initialize == nullptr || plugin.finalize == nullptr || getFactory == nullptr || !initialize()) {
        report(false, plugin.name + ": the module's entry points are missing or InitDll refused");
        return false;
    }
    plugin.factory = getFactory();
    if (plugin.factory == nullptr || plugin.factory->countClasses() < 1) {
        report(false, plugin.name + ": no plug-in class in the factory");
        return false;
    }
    St::PClassInfo classInfo{};
    if (plugin.factory->getClassInfo(0, &classInfo) != St::kResultOk) {
        report(false, plugin.name + ": the factory would not describe its class");
        return false;
    }
    if (plugin.factory->createInstance(classInfo.cid, Vst::IComponent::iid,
                                       reinterpret_cast<void**>(&plugin.object)) != St::kResultOk ||
        plugin.object == nullptr) {
        report(false, plugin.name + ": createInstance failed");
        return false;
    }
    if (plugin.object->queryInterface(Vst::IComponent::iid, reinterpret_cast<void**>(&plugin.component)) !=
        St::kResultOk) {
        report(false, plugin.name + ": the object is not an IComponent");
        return false;
    }
    step(plugin.name + ": IComponent::initialize");
    if (plugin.component->initialize(&hostApplication) != St::kResultOk) {
        report(false, plugin.name + ": IComponent::initialize failed");
        return false;
    }
    if (plugin.object->queryInterface(Vst::IEditController::iid, reinterpret_cast<void**>(&plugin.controller)) !=
        St::kResultOk) {
        report(false, plugin.name + ": the object is not an IEditController");
        return false;
    }
    report(true, plugin.name + ": loaded and initialized");
    return true;
}

/// createView and attached: the two calls no other check in this repository makes.
/// A plug-in with no editor answers nullptr, which is a legitimate answer and not a failure.
bool openEditor(Loaded& plugin) {
    step(plugin.name + ": createView");
    plugin.view = plugin.controller->createView(Vst::ViewType::kEditor);
    if (plugin.view == nullptr) {
        report(true, plugin.name + ": has no editor (createView returned nullptr), which is allowed");
        return true;
    }
    if (plugin.view->isPlatformTypeSupported(St::kPlatformTypeHWND) != St::kResultTrue) {
        report(false, plugin.name + ": the view does not accept an HWND");
        return false;
    }
    St::ViewRect rect{};
    if (plugin.view->getSize(&rect) != St::kResultOk || rect.right <= rect.left || rect.bottom <= rect.top) {
        report(false, plugin.name + ": getSize did not answer a usable rectangle");
        return false;
    }
    plugin.frame = createHostFrame(rect.right - rect.left, rect.bottom - rect.top);
    if (plugin.frame == nullptr) {
        report(false, plugin.name + ": the probe could not create a host frame");
        return false;
    }
    step(plugin.name + ": attached");
    const St::tresult attached = plugin.view->attached(plugin.frame, St::kPlatformTypeHWND);
    plugin.attached = attached == St::kResultOk;
    report(plugin.attached, plugin.name + ": attached() returned " +
                                (plugin.attached ? "kResultOk" : "FAILURE (" + std::to_string(attached) + ")") +
                                ", asking for " + std::to_string(rect.right - rect.left) + "x" +
                                std::to_string(rect.bottom - rect.top));
    if (!plugin.attached) {
        return false;
    }
    pump(120);
    if (GetWindow(plugin.frame, GW_CHILD) == nullptr) {
        report(false, plugin.name + ": attached() succeeded but no child window exists in the frame");
        return false;
    }
    return true;
}

/// Whether a module with this path is mapped in the process, without taking a reference on it: a
/// check that took one would itself keep the module mapped.
HMODULE mappedModule(const std::filesystem::path& path) {
    HMODULE found = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, path.c_str(), &found) == 0) {
        return nullptr;
    }
    return found;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    // A modern host is per-monitor v2 aware; the plug-in inherits the parent's context.
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    bool unloadFirst = false;
    std::vector<std::filesystem::path> paths;
    for (int i = 1; i < argc; ++i) {
        const std::wstring_view argument(argv[i]);
        if (argument == L"--unload-first") {
            unloadFirst = true;
        } else {
            paths.emplace_back(argument);
        }
    }
    if (paths.empty()) {
        std::fputs("usage: keel-vst3-editor-probe [--unload-first] <bundle binary> [<bundle binary> ...]\n", stderr);
        return 2;
    }

    std::vector<Loaded> plugins(paths.size());
    std::vector<Loaded*> live;
    for (std::size_t i = 0; i < paths.size(); ++i) {
        plugins[i].path = std::filesystem::absolute(paths[i]);
        plugins[i].name = narrow(plugins[i].path.stem().wstring());
        live.push_back(&plugins[i]);
    }

    // Every bundle loaded and every editor open at once: a host's normal state.
    for (Loaded& plugin : plugins) {
        if (open(plugin)) {
            static_cast<void>(openEditor(plugin));
        }
    }
    checkWindowOwnership(live);

    // The control for the unload check at the end: each loaded bundle is found by the path that check
    // will look it up by, as the very module LoadLibrary returned. Without it, a path that never
    // matched would make "unmapped" pass without testing anything.
    std::vector<bool> loaded(plugins.size(), false);
    for (std::size_t i = 0; i < plugins.size(); ++i) {
        if (plugins[i].module == nullptr) {
            continue;
        }
        loaded[i] = true;
        report(mappedModule(plugins[i].path) == plugins[i].module,
               plugins[i].name + ": found by its path before FreeLibrary, as the module LoadLibrary returned");
    }

    if (unloadFirst && plugins.size() > 1) {
        std::printf("\n-- unloading %s, as a host does after scanning it --\n", plugins.front().name.c_str());
        plugins.front().close();
        live.erase(live.begin());
        checkWindowOwnership(live);
        // The survivors' windows are now driven by whatever the class still points at.
        for (std::size_t i = 1; i < plugins.size(); ++i) {
            if (plugins[i].view == nullptr) {
                continue;
            }
            plugins[i].detach();
            plugins[i].frame = createHostFrame(400, 300);
            const St::tresult again = plugins[i].view->attached(plugins[i].frame, St::kPlatformTypeHWND);
            plugins[i].attached = again == St::kResultOk;
            report(plugins[i].attached, plugins[i].name + ": re-attached after the first bundle was unloaded");
            pump(120);
        }
    }

    for (Loaded& plugin : plugins) {
        plugin.close();
    }

    // Every bundle is gone once its last instance is released, ExitDll has run and the module is
    // freed. A thread the C runtime started with its procedure in the bundle (base::Thread,
    // std::thread, and so rt::WorkerPool or a future job pool) holds a reference on the module until
    // it ends, so one that survived ExitDll and FreeLibrary shows here as a module still mapped.
    // Checked after every close, so a bundle listed twice, or unloaded early by --unload-first, is
    // judged only once all its references are released. What this cannot see: a thread joined only in
    // ExitDll passes, because close() calls ExitDll before FreeLibrary as a well-behaved host does,
    // and a host that never calls ExitDll would leak it (ADR-0050: the last close is the only join
    // point every host guarantees); a thread made with CreateThread takes no reference (the module
    // unmaps under it and the process crashes later); and COM objects the bundle handed out (a drop
    // target, an accessibility provider) do not pin it either. Today's example bundles start no
    // thread, so this is a regression guard.
    for (std::size_t i = 0; i < plugins.size(); ++i) {
        if (!loaded[i]) {
            continue;
        }
        const bool mapped = mappedModule(plugins[i].path) != nullptr;
        report(!mapped, plugins[i].name + (mapped ? ": still mapped after FreeLibrary - a thread or a reference "
                                                     "outlived the bundle"
                                                   : ": unmapped after FreeLibrary"));
    }
    std::printf("\nkeel-vst3-editor-probe: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
