// The Windows half of M38 (docs/UI_DESIGN.md §10): the Common Item Dialog behind Keel's
// FileDialogRequest, an OLE drop target that turns a drag carrying files into scene drops, and the
// data object and drop source that drag files out of a Keel window. All plain COM under the
// framework's build flags, so each implements IUnknown by hand (no RTTI, no exceptions) exactly as
// the device backend's notification sink does.

#include "win32_support.hpp"

#include <atomic>
#include <cstddef>
#include <cstring>

#include <shellapi.h>      // DragQueryFileW
#include <shlobj_core.h>   // DROPFILES, SHCreateStdEnumFmtEtc
#include <shobjidl_core.h> // IFileOpenDialog, IFileSaveDialog

namespace keel::ui::platform::detail {

namespace {

/// One filter's pattern list: "*.wav;*.aiff", or "*.*" for a filter that names no extension.
std::wstring patternsOf(const FileFilter& filter) {
    if (filter.extensions.empty()) {
        return L"*.*";
    }
    std::wstring out;
    for (const std::string& extension : filter.extensions) {
        if (!out.empty()) {
            out += L';';
        }
        out += L"*.";
        out += widen(extension);
    }
    return out;
}

/// The path of one shell item as UTF-8; empty when it has no file-system path (a search result,
/// a device folder), which the caller drops rather than reporting as a path that cannot be opened.
std::string pathOf(IShellItem& item) {
    PWSTR wide = nullptr;
    if (FAILED(item.GetDisplayName(SIGDN_FILESYSPATH, &wide)) || wide == nullptr) {
        return {};
    }
    std::string out = narrow(wide);
    CoTaskMemFree(wide);
    return out;
}

/// The strings a COMDLG_FILTERSPEC points at, which must outlive the dialog: the shell is not
/// documented to copy them at SetFileTypes, so the caller keeps this alive until Show has returned.
struct FilterStrings {
    std::vector<std::wstring> names;
    std::vector<std::wstring> patterns;
    std::vector<COMDLG_FILTERSPEC> specs;
};

void applyFilters(IFileDialog& dialog, const FileDialogRequest& request, FilterStrings& kept) {
    if (request.filters.empty()) {
        return;
    }
    kept.names.reserve(request.filters.size());
    kept.patterns.reserve(request.filters.size());
    for (const FileFilter& filter : request.filters) {
        kept.names.push_back(widen(filter.name));
        kept.patterns.push_back(patternsOf(filter));
    }
    kept.specs.reserve(request.filters.size());
    for (std::size_t i = 0; i < request.filters.size(); ++i) {
        kept.specs.push_back(COMDLG_FILTERSPEC{kept.names[i].c_str(), kept.patterns[i].c_str()});
    }
    dialog.SetFileTypes(static_cast<UINT>(kept.specs.size()), kept.specs.data());
    // The shell numbers its file types from one.
    const std::size_t selected = std::min(request.selectedFilter, request.filters.size() - 1);
    dialog.SetFileTypeIndex(static_cast<UINT>(selected + 1));
}

void applyStartDirectory(IFileDialog& dialog, const std::string& directory) {
    if (directory.empty()) {
        return;
    }
    ComRef<IShellItem> folder;
    const std::wstring wide = widen(directory);
    if (SUCCEEDED(SHCreateItemFromParsingName(wide.c_str(), nullptr, IID_PPV_ARGS(folder.put())))) {
        // A folder the user has already navigated away from should not be forced back on them,
        // so this is the starting place, not the enforced one.
        dialog.SetDefaultFolder(folder.get());
    }
}

} // namespace

bool runFileDialog(HWND owner, const FileDialogRequest& request, FileDialogResult& out) {
    out.paths.clear();
    const bool save = request.kind == FileDialogKind::SaveFile;
    ComRef<IFileDialog> dialog;
    const HRESULT created =
        save ? CoCreateInstance(__uuidof(FileSaveDialog), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(dialog.put()))
             : CoCreateInstance(__uuidof(FileOpenDialog), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(dialog.put()));
    if (FAILED(created) || !dialog) {
        return false;
    }

    DWORD options = 0;
    dialog->GetOptions(&options);
    options |= FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR;
    if (request.kind == FileDialogKind::OpenFiles) {
        options |= FOS_ALLOWMULTISELECT;
    }
    if (request.kind == FileDialogKind::ChooseFolder) {
        options |= FOS_PICKFOLDERS;
    }
    if (save) {
        options |= FOS_OVERWRITEPROMPT;
    } else {
        options |= FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST;
    }
    dialog->SetOptions(options);

    if (!request.title.empty()) {
        dialog->SetTitle(widen(request.title).c_str());
    }
    if (!request.suggestedName.empty()) {
        dialog->SetFileName(widen(request.suggestedName).c_str());
    }
    FilterStrings filters; // outlives Show below
    if (request.kind != FileDialogKind::ChooseFolder) {
        applyFilters(*dialog, request, filters);
        std::string extension = request.defaultExtension;
        if (extension.empty() && !request.filters.empty()) {
            const FileFilter& first = request.filters[std::min(request.selectedFilter, request.filters.size() - 1)];
            if (!first.extensions.empty()) {
                extension = first.extensions.front();
            }
        }
        if (!extension.empty()) {
            dialog->SetDefaultExtension(widen(extension).c_str());
        }
    }
    applyStartDirectory(*dialog, request.startDirectory);

    // Show runs the platform's own modal loop; the caller has already left scene routing.
    if (FAILED(dialog->Show(owner))) {
        return false; // cancelled, or the shell refused
    }

    if (request.kind == FileDialogKind::OpenFiles) {
        ComRef<IFileOpenDialog> open;
        if (FAILED(dialog->QueryInterface(IID_PPV_ARGS(open.put()))) || !open) {
            return false;
        }
        ComRef<IShellItemArray> items;
        if (FAILED(open->GetResults(items.put())) || !items) {
            return false;
        }
        DWORD count = 0;
        items->GetCount(&count);
        out.paths.reserve(count);
        for (DWORD i = 0; i < count; ++i) {
            ComRef<IShellItem> item;
            if (FAILED(items->GetItemAt(i, item.put())) || !item) {
                continue;
            }
            std::string path = pathOf(*item);
            if (!path.empty()) {
                out.paths.push_back(std::move(path));
            }
        }
        return !out.paths.empty();
    }

    ComRef<IShellItem> item;
    if (FAILED(dialog->GetResult(item.put())) || !item) {
        return false;
    }
    std::string path = pathOf(*item);
    if (path.empty()) {
        return false;
    }
    out.paths.push_back(std::move(path));
    return true;
}

// ---- drops ---------------------------------------------------------------------------------------

namespace {

/// The file paths a data object carries, or none when it carries something else. The list is read
/// once per drag, on entry, because the later callbacks are not given the data object.
std::vector<std::string> filesOf(IDataObject* data) {
    std::vector<std::string> paths;
    if (data == nullptr) {
        return paths;
    }
    FORMATETC format{};
    format.cfFormat = CF_HDROP;
    format.dwAspect = DVASPECT_CONTENT;
    format.lindex = -1;
    format.tymed = TYMED_HGLOBAL;
    STGMEDIUM medium{};
    if (FAILED(data->GetData(&format, &medium))) {
        return paths;
    }
    if (auto handle = static_cast<HDROP>(GlobalLock(medium.hGlobal)); handle != nullptr) {
        const UINT count = DragQueryFileW(handle, 0xFFFFFFFFu, nullptr, 0);
        paths.reserve(count);
        std::wstring buffer;
        for (UINT i = 0; i < count; ++i) {
            const UINT length = DragQueryFileW(handle, i, nullptr, 0);
            buffer.assign(static_cast<std::size_t>(length) + 1, L'\0');
            if (DragQueryFileW(handle, i, buffer.data(), length + 1) != 0) {
                paths.push_back(narrow(buffer.c_str()));
            }
        }
        GlobalUnlock(medium.hGlobal);
    }
    ReleaseStgMedium(&medium);
    return paths;
}

/// The OLE target registered on a Keel window. It holds the paths for the length of one drag and
/// reports every move to the sink, which answers whether the scene would take a drop there.
class FileDropTarget final : public IDropTarget {
public:
    explicit FileDropTarget(DropSink& sink) : sink_(&sink) {}

    /// Called from revokeFileDrops: the window is going away and must not be reported to again.
    void detach() noexcept { sink_ = nullptr; }

    // ---- IUnknown ------------------------------------------------------------------------------
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        // __uuidof rather than the IID_ constants, which would need uuid.lib linked.
        if (IsEqualIID(riid, __uuidof(IUnknown)) || IsEqualIID(riid, __uuidof(IDropTarget))) {
            *out = static_cast<IDropTarget*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(refs_.fetch_add(1) + 1); }
    ULONG STDMETHODCALLTYPE Release() override {
        const long left = refs_.fetch_sub(1) - 1;
        if (left == 0) {
            delete this;
        }
        return static_cast<ULONG>(left);
    }

    // ---- IDropTarget ---------------------------------------------------------------------------
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD keys, POINTL point, DWORD* effect) override {
        static_cast<void>(keys);
        paths_ = filesOf(data);
        return report(DropKind::Over, point, effect);
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD keys, POINTL point, DWORD* effect) override {
        static_cast<void>(keys);
        return report(DropKind::Over, point, effect);
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override {
        if (!paths_.empty() && sink_ != nullptr) {
            static_cast<void>(sink_->fileDrag(DropKind::Leave, POINT{0, 0}, paths_));
        }
        paths_.clear();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD keys, POINTL point, DWORD* effect) override {
        static_cast<void>(keys);
        if (paths_.empty()) {
            paths_ = filesOf(data); // a drag that never entered (a synthetic drop) still carries files
        }
        const HRESULT result = report(DropKind::Drop, point, effect);
        paths_.clear();
        return result;
    }

private:
    HRESULT report(DropKind kind, POINTL point, DWORD* effect) {
        const bool taken = !paths_.empty() && sink_ != nullptr && sink_->fileDrag(kind, POINT{point.x, point.y}, paths_);
        if (effect != nullptr) {
            *effect = taken ? DROPEFFECT_COPY : DROPEFFECT_NONE;
        }
        return S_OK;
    }

    std::atomic<long> refs_{1};
    DropSink* sink_;
    std::vector<std::string> paths_;
};

} // namespace

IDropTarget* registerFileDrops(HWND hwnd, DropSink& sink) {
    if (hwnd == nullptr) {
        return nullptr;
    }
    auto* target = new FileDropTarget(sink);
    if (FAILED(RegisterDragDrop(hwnd, target))) {
        target->Release();
        return nullptr;
    }
    return target;
}

void revokeFileDrops(HWND hwnd, IDropTarget* target) {
    if (target == nullptr) {
        return;
    }
    if (hwnd != nullptr) {
        RevokeDragDrop(hwnd);
    }
    static_cast<FileDropTarget*>(target)->detach();
    target->Release();
}

// ---- drags out -----------------------------------------------------------------------------------

namespace {

/// The one format a file drag offers: a file list in global memory.
[[nodiscard]] FORMATETC fileListFormat() noexcept {
    FORMATETC format{};
    format.cfFormat = CF_HDROP;
    format.dwAspect = DVASPECT_CONTENT;
    format.lindex = -1;
    format.tymed = TYMED_HGLOBAL;
    return format;
}

/// A fresh copy of the list in the shape CF_HDROP has: DROPFILES, then each path with its
/// terminator, the list ended by a second one. Wide, so any name the file system holds survives.
/// Each GetData hands out its own copy, because the receiver frees what it is given.
HGLOBAL dropFilesOf(const std::vector<std::wstring>& paths) {
    std::size_t characters = 1;
    for (const std::wstring& p : paths) {
        characters += p.size() + 1;
    }
    HGLOBAL handle = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPFILES) + characters * sizeof(wchar_t));
    if (handle == nullptr) {
        return nullptr;
    }
    auto* header = static_cast<DROPFILES*>(GlobalLock(handle));
    if (header == nullptr) {
        GlobalFree(handle);
        return nullptr;
    }
    header->pFiles = sizeof(DROPFILES);
    header->fWide = TRUE;
    auto* text = reinterpret_cast<wchar_t*>(reinterpret_cast<std::byte*>(header) + sizeof(DROPFILES));
    for (const std::wstring& p : paths) {
        std::memcpy(text, p.c_str(), (p.size() + 1) * sizeof(wchar_t));
        text += p.size() + 1;
    }
    *text = L'\0';
    GlobalUnlock(handle);
    return handle;
}

/// What a drag out of a Keel window carries. It offers the file list and nothing else, and takes
/// nothing written to it; no drag image is set up either, so the drag shows the pointer alone.
class FileDataObject final : public IDataObject {
public:
    explicit FileDataObject(std::vector<std::wstring> paths) : paths_(std::move(paths)) {}

    // ---- IUnknown ------------------------------------------------------------------------------
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        if (IsEqualIID(riid, __uuidof(IUnknown)) || IsEqualIID(riid, __uuidof(IDataObject))) {
            *out = static_cast<IDataObject*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(refs_.fetch_add(1) + 1); }
    ULONG STDMETHODCALLTYPE Release() override {
        const long left = refs_.fetch_sub(1) - 1;
        if (left == 0) {
            delete this;
        }
        return static_cast<ULONG>(left);
    }

    // ---- IDataObject ---------------------------------------------------------------------------
    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* format, STGMEDIUM* medium) override {
        if (format == nullptr || medium == nullptr) {
            return E_INVALIDARG;
        }
        if (QueryGetData(format) != S_OK) {
            return DV_E_FORMATETC;
        }
        HGLOBAL handle = dropFilesOf(paths_);
        if (handle == nullptr) {
            return E_OUTOFMEMORY;
        }
        medium->tymed = TYMED_HGLOBAL;
        medium->hGlobal = handle;
        medium->pUnkForRelease = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* format) override {
        if (format == nullptr) {
            return E_INVALIDARG;
        }
        const bool files = format->cfFormat == CF_HDROP && (format->tymed & TYMED_HGLOBAL) != 0 &&
                           format->dwAspect == DVASPECT_CONTENT;
        return files ? S_OK : DV_E_FORMATETC;
    }
    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC*, FORMATETC* out) override {
        if (out != nullptr) {
            out->ptd = nullptr;
        }
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC*, STGMEDIUM*, BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD direction, IEnumFORMATETC** out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        *out = nullptr;
        if (direction != DATADIR_GET) {
            return E_NOTIMPL;
        }
        // Some targets list what a drag offers before they ask for any of it.
        FORMATETC format = fileListFormat();
        return SHCreateStdEnumFmtEtc(1, &format, out);
    }
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override { return OLE_E_ADVISENOTSUPPORTED; }

private:
    std::atomic<long> refs_{1};
    std::vector<std::wstring> paths_;
};

/// Decides, as the platform's drag loop polls it, whether the drag goes on.
class FileDropSource final : public IDropSource {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        if (IsEqualIID(riid, __uuidof(IUnknown)) || IsEqualIID(riid, __uuidof(IDropSource))) {
            *out = static_cast<IDropSource*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(refs_.fetch_add(1) + 1); }
    ULONG STDMETHODCALLTYPE Release() override {
        const long left = refs_.fetch_sub(1) - 1;
        if (left == 0) {
            delete this;
        }
        return static_cast<ULONG>(left);
    }

    HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL escape, DWORD keys) override {
        if (escape != FALSE) {
            return DRAGDROP_S_CANCEL;
        }
        // Let go of the button that carries the files - either one, since a person with the
        // buttons swapped drags with the right - and they land wherever the pointer is.
        if ((keys & (MK_LBUTTON | MK_RBUTTON)) == 0) {
            return DRAGDROP_S_DROP;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD) override { return DRAGDROP_S_USEDEFAULTCURSORS; }

private:
    std::atomic<long> refs_{1};
};

} // namespace

IDataObject* createFileDataObject(const std::vector<std::string>& paths) {
    std::vector<std::wstring> wide;
    wide.reserve(paths.size());
    for (const std::string& path : paths) {
        wide.push_back(widen(path));
    }
    return new FileDataObject(std::move(wide));
}

IDropSource* createFileDropSource() { return new FileDropSource(); }

bool runFileDrag(const std::vector<std::string>& paths) {
    IDataObject* data = createFileDataObject(paths);
    IDropSource* source = createFileDropSource();
    DWORD effect = DROPEFFECT_NONE;
    const HRESULT result = DoDragDrop(data, source, DROPEFFECT_COPY, &effect);
    source->Release();
    data->Release();
    return result == DRAGDROP_S_DROP && effect != DROPEFFECT_NONE;
}

namespace {

/// The device's state now, not the queue's. GetAsyncKeyState reads the physical buttons, so with
/// the buttons swapped the primary one is VK_RBUTTON.
bool physicalPrimaryButtonHeld() noexcept {
    const int button = GetSystemMetrics(SM_SWAPBUTTON) != 0 ? VK_RBUTTON : VK_LBUTTON;
    return (GetAsyncKeyState(button) & 0x8000) != 0;
}

std::atomic<ButtonProbe> gButtonProbe{&physicalPrimaryButtonHeld};
std::atomic<FileDragRunner> gDragRunner{&runFileDrag};

} // namespace

bool primaryButtonHeld() noexcept { return gButtonProbe.load(std::memory_order_acquire)(); }

ButtonProbe replacePrimaryButtonProbe(ButtonProbe probe) noexcept {
    return gButtonProbe.exchange(probe != nullptr ? probe : &physicalPrimaryButtonHeld, std::memory_order_acq_rel);
}

bool startFileDrag(const std::vector<std::string>& paths) { return gDragRunner.load(std::memory_order_acquire)(paths); }

FileDragRunner replaceFileDragRunner(FileDragRunner runner) noexcept {
    return gDragRunner.exchange(runner != nullptr ? runner : &runFileDrag, std::memory_order_acq_rel);
}

} // namespace keel::ui::platform::detail
