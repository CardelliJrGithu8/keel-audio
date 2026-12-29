#include "engine.hpp"

#include "codec.hpp"

#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <set>

#include <windows.h>

#include <objbase.h>
#include <shlguid.h>
#include <shlobj.h>

namespace keel::installer {
namespace {

constexpr wchar_t kStaged[] = L".keel-new";
constexpr wchar_t kAside[] = L".keel-old";
constexpr std::uint64_t kSpaceMargin = std::uint64_t{1} << 20;
constexpr std::uint64_t kRecordLimit = std::uint64_t{16} << 20;

[[nodiscard]] bool exists(const std::wstring& path) noexcept { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }

[[nodiscard]] bool isDirectory(const std::wstring& path) noexcept {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

/// The errors a file returns while a running program - usually a host with the plug-in loaded - holds it.
[[nodiscard]] bool heldByAProgram(DWORD error) noexcept {
    return error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION || error == ERROR_ACCESS_DENIED || error == ERROR_USER_MAPPED_FILE;
}

[[nodiscard]] std::wstring parentOf(const std::wstring& path) {
    const std::size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

[[nodiscard]] std::wstring upperPath(std::wstring path) {
    if (!path.empty()) {
        CharUpperBuffW(path.data(), static_cast<DWORD>(path.size()));
    }
    return path;
}

[[nodiscard]] bool endsWith(std::wstring_view text, std::wstring_view tail) noexcept {
    return text.size() >= tail.size() && text.substr(text.size() - tail.size()) == tail;
}

/// Whether `path` lies inside `folder`, compared without case.
[[nodiscard]] bool inside(std::wstring_view path, std::wstring_view folder) noexcept {
    while (!folder.empty() && (folder.back() == L'\\' || folder.back() == L'/')) {
        folder.remove_suffix(1);
    }
    return !folder.empty() && path.size() > folder.size() + 1 && path[folder.size()] == L'\\' && samePath(path.substr(0, folder.size()), folder);
}

[[nodiscard]] std::wstring megabytes(std::uint64_t bytes) { return std::to_wstring((bytes + (1u << 20) - 1) >> 20) + L" MB"; }

[[nodiscard]] Outcome writeWhole(const std::wstring& path, std::span<const std::uint8_t> bytes) {
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return systemFailure(L"Could not write " + path, GetLastError());
    }
    while (!bytes.empty()) {
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(bytes.size(), std::size_t{1} << 30));
        DWORD written = 0;
        if (!WriteFile(file, bytes.data(), chunk, &written, nullptr) || written != chunk) {
            const DWORD error = GetLastError();
            CloseHandle(file);
            DeleteFileW(path.c_str());
            return systemFailure(L"Could not write " + path, error);
        }
        bytes = bytes.subspan(chunk);
    }
    if (!CloseHandle(file)) {
        return systemFailure(L"Could not finish writing " + path, GetLastError());
    }
    return Outcome::success();
}

[[nodiscard]] Outcome readWhole(const std::wstring& path, std::string& text, std::uint64_t limit) {
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return systemFailure(L"Could not read " + path, GetLastError());
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 || static_cast<std::uint64_t>(size.QuadPart) > limit) {
        CloseHandle(file);
        return Outcome::failure(L"Could not read " + path + L": it is not the file it should be.");
    }
    text.resize(static_cast<std::size_t>(size.QuadPart));
    DWORD read = 0;
    const BOOL done = text.empty() ? TRUE : ReadFile(file, text.data(), static_cast<DWORD>(text.size()), &read, nullptr);
    CloseHandle(file);
    if (!done || read != text.size()) {
        return Outcome::failure(L"Could not read " + path);
    }
    return Outcome::success();
}

/// Creates `directory` and each missing parent, appending every directory it created to `created`,
/// parents first.
[[nodiscard]] Outcome makeDirectories(const std::wstring& directory, std::vector<std::wstring>& created) {
    std::vector<std::wstring> missing;
    std::wstring cursor = directory;
    while (cursor.size() > 3 && !isDirectory(cursor)) {
        if (exists(cursor)) {
            return Outcome::failure(L"Could not create the folder " + cursor + L": a file has that name.");
        }
        missing.push_back(cursor);
        cursor = parentOf(cursor);
    }
    for (auto it = missing.rbegin(); it != missing.rend(); ++it) {
        if (CreateDirectoryW(it->c_str(), nullptr)) {
            created.push_back(*it);
        } else if (GetLastError() != ERROR_ALREADY_EXISTS) {
            return systemFailure(L"Could not create the folder " + *it, GetLastError());
        }
    }
    return Outcome::success();
}

/// Refuses an installation that cannot fit, before a single file moves.
[[nodiscard]] Outcome checkSpace(const std::vector<std::pair<std::wstring, std::uint64_t>>& needs) {
    struct Volume {
        std::wstring name;
        std::wstring existing;
        std::uint64_t need = 0;
    };
    std::vector<Volume> volumes;
    for (const auto& [destination, bytes] : needs) {
        std::wstring existing = parentOf(destination);
        while (existing.size() > 3 && !isDirectory(existing)) {
            existing = parentOf(existing);
        }
        wchar_t volume[MAX_PATH]{};
        if (existing.empty() || !GetVolumePathNameW(existing.c_str(), volume, MAX_PATH)) {
            continue;
        }
        const std::wstring name = upperPath(volume);
        auto found = std::find_if(volumes.begin(), volumes.end(), [&name](const Volume& v) { return v.name == name; });
        if (found == volumes.end()) {
            volumes.push_back({name, existing, 0});
            found = volumes.end() - 1;
        }
        found->need += bytes;
    }
    for (const Volume& volume : volumes) {
        ULARGE_INTEGER available{};
        if (GetDiskFreeSpaceExW(volume.existing.c_str(), &available, nullptr, nullptr) && available.QuadPart < volume.need + kSpaceMargin) {
            return Outcome::failure(L"There is not enough space on " + volume.name + L": " + megabytes(volume.need) + L" are needed and " +
                                    megabytes(available.QuadPart) + L" are free.");
        }
    }
    return Outcome::success();
}

/// Removes a file now or, when a running program holds it on a machine, moves it aside and removes it
/// at the next restart. Under a test root a held file is only logged.
void removeFile(const Environment& environment, const std::wstring& path, EngineResult& result, Log& log) {
    if (DeleteFileW(path.c_str())) {
        return;
    }
    const DWORD error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
        return;
    }
    if (environment.testRoot || !heldByAProgram(error)) {
        log.line(L"Could not remove " + path + L": " + systemMessage(error));
        return;
    }
    std::wstring pending = path;
    if (!endsWith(path, kAside) && MoveFileExW(path.c_str(), (path + kAside).c_str(), MOVEFILE_REPLACE_EXISTING)) {
        pending = path + kAside;
    }
    if (MoveFileExW(pending.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT)) {
        result.restartRequired = true;
        log.line(L"Held by a program; removed at the next restart: " + pending);
    } else {
        log.line(L"Could not schedule the removal of " + pending + L": " + systemMessage(GetLastError()));
    }
}

[[nodiscard]] Outcome createShortcut(const std::wstring& link, const std::wstring& target, const std::wstring& workingDirectory) {
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IShellLinkW* shell = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, reinterpret_cast<void**>(&shell));
    if (SUCCEEDED(hr)) {
        shell->SetPath(target.c_str());
        shell->SetWorkingDirectory(workingDirectory.c_str());
        shell->SetIconLocation(target.c_str(), 0);
        IPersistFile* file = nullptr;
        hr = shell->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&file));
        if (SUCCEEDED(hr)) {
            hr = file->Save(link.c_str(), TRUE);
            file->Release();
        }
        shell->Release();
    }
    if (SUCCEEDED(initialized)) {
        CoUninitialize();
    }
    return SUCCEEDED(hr) ? Outcome::success() : systemFailure(L"Could not create the shortcut " + link, static_cast<unsigned long>(hr));
}

[[nodiscard]] Outcome knownFolder(const KNOWNFOLDERID& id, std::wstring& path) {
    PWSTR found = nullptr;
    const HRESULT hr = SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &found);
    if (FAILED(hr)) {
        CoTaskMemFree(found);
        return systemFailure(L"Could not find a system folder", static_cast<unsigned long>(hr));
    }
    path = found;
    CoTaskMemFree(found);
    return Outcome::success();
}

[[nodiscard]] std::wstring today() {
    SYSTEMTIME now{};
    GetLocalTime(&now);
    wchar_t text[16];
    swprintf_s(text, L"%04u%02u%02u", now.wYear, now.wMonth, now.wDay);
    return text;
}

/// A record's folders are this environment's, so acting on the record stays inside them. A damaged or
/// foreign record is refused rather than trusted with deletions.
[[nodiscard]] bool confined(const Environment& environment, const InstallRecord& record, const std::wstring& productDirectory) noexcept {
    return samePath(record.productRoot, productDirectory) && (record.vst3Root.empty() || samePath(record.vst3Root, environment.vst3Root)) &&
           (record.clapRoot.empty() || samePath(record.clapRoot, environment.clapRoot));
}

} // namespace

// ---- Environment and log --------------------------------------------------------------------------------

Outcome Environment::forMachine(Environment& environment) {
    Environment found;
    std::wstring common;
    Outcome outcome = knownFolder(FOLDERID_ProgramFilesCommon, common);
    if (outcome.ok) {
        outcome = knownFolder(FOLDERID_ProgramFiles, found.programFiles);
    }
    if (outcome.ok) {
        outcome = knownFolder(FOLDERID_CommonPrograms, found.startMenu);
    }
    if (!outcome.ok) {
        return outcome;
    }
    found.vst3Root = common + L"\\VST3";
    found.clapRoot = common + L"\\CLAP";
    environment = std::move(found);
    return Outcome::success();
}

Environment Environment::underRoot(const std::wstring& root) {
    Environment environment;
    environment.vst3Root = root + L"\\Common Files\\VST3";
    environment.clapRoot = root + L"\\Common Files\\CLAP";
    environment.programFiles = root + L"\\Program Files";
    environment.startMenu = root + L"\\Start Menu\\Programs";
    environment.hive = root + L"\\registry.hive";
    environment.testRoot = true;
    return environment;
}

std::wstring Environment::productDirectory(const ProductInfo& product) const {
    return programFiles + L"\\" + folderName(product.vendor, L"Vendor") + L"\\" + folderName(product.name, L"Product");
}

std::wstring Environment::rootPath(Root root, const std::wstring& productDirectory) const {
    switch (root) {
    case Root::Vst3:
        return vst3Root;
    case Root::Clap:
        return clapRoot;
    case Root::Product:
        return productDirectory;
    }
    return productDirectory;
}

Outcome Environment::openRegistry(Registry& registry) const {
    if (!testRoot) {
        return Registry::openMachine(registry);
    }
    std::vector<std::wstring> created;
    if (Outcome made = makeDirectories(parentOf(hive), created); !made.ok) {
        return made;
    }
    return Registry::openHive(hive, registry);
}

Log::Log(const std::wstring& path) : path_(path) {
    // A test root's log opens before anything else has created the root.
    std::vector<std::wstring> created;
    static_cast<void>(makeDirectories(parentOf(path), created));
    const HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        file_ = file;
    }
}

Log::~Log() {
    if (file_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(file_));
    }
}

void Log::line(std::wstring_view text) {
    if (file_ == nullptr) {
        return;
    }
    SYSTEMTIME now{};
    GetLocalTime(&now);
    char stamp[32];
    std::snprintf(stamp, sizeof stamp, "%04u-%02u-%02u %02u:%02u:%02u ", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
    const std::string out = std::string(stamp) + narrow(text) + "\r\n";
    DWORD written = 0;
    static_cast<void>(WriteFile(static_cast<HANDLE>(file_), out.data(), static_cast<DWORD>(out.size()), &written, nullptr));
}

// ---- selection ----------------------------------------------------------------------------------------------

std::vector<bool> defaultSelection(const Manifest& manifest) {
    std::vector<bool> selected;
    selected.reserve(manifest.components.size());
    for (const Component& component : manifest.components) {
        selected.push_back(component.required || component.selectedByDefault);
    }
    return selected;
}

std::uint64_t requiredBytes(const Manifest& manifest, const std::vector<bool>& selected) {
    std::uint64_t total = 0;
    for (const FileEntry& file : manifest.files) {
        if (file.component < selected.size() && (selected[file.component] || manifest.components[file.component].required)) {
            total += file.size;
        }
    }
    return total;
}

Outcome readRecord(const std::wstring& productDirectory, InstallRecord& record) {
    std::string text;
    if (Outcome read = readWhole(productDirectory + L"\\" + kRecordFileName, text, kRecordLimit); !read.ok) {
        return read;
    }
    return decodeRecord(text, record);
}

// ---- install -----------------------------------------------------------------------------------------------

EngineResult install(const Environment& environment, const Manifest& manifest, std::span<const std::uint8_t> payload,
                     std::vector<bool> selected, bool allowDowngrade, Observer& observer, Log& log) {
    EngineResult result;
    if (selected.size() != manifest.components.size()) {
        selected = defaultSelection(manifest);
    }
    for (std::size_t i = 0; i < manifest.components.size(); ++i) {
        if (manifest.components[i].required) {
            selected[i] = true;
        }
    }
    const std::wstring product = widen(manifest.product.name);
    const std::wstring productDirectory = environment.productDirectory(manifest.product);
    log.line(L"Installing " + product + L" " + widen(manifest.product.version) + L" into " + productDirectory);

    Registry registry;
    if (Outcome opened = environment.openRegistry(registry); !opened.ok) {
        result.outcome = opened;
        return result;
    }

    // The previous installation, found through its uninstall entry or at the usual place.
    InstallRecord previous;
    bool hasPrevious = false;
    {
        UninstallEntry entry;
        bool found = false;
        static_cast<void>(registry.read(manifest.product.id, entry, found));
        std::wstring location = found && !entry.installLocation.empty() ? entry.installLocation : productDirectory;
        if (readRecord(location, previous).ok && previous.productId == manifest.product.id) {
            hasPrevious = true;
        } else if (!samePath(location, productDirectory) && readRecord(productDirectory, previous).ok && previous.productId == manifest.product.id) {
            location = productDirectory;
            hasPrevious = true;
        }
        if (hasPrevious && !confined(environment, previous, location)) {
            log.line(L"The previous install record names other folders; it is not used to remove old files.");
            hasPrevious = false;
        }
    }
    if (hasPrevious) {
        log.line(L"Found an installed version " + widen(previous.version));
        if (compareVersions(previous.version, manifest.product.version) > 0 && !allowDowngrade) {
            result.newerInstalled = true;
            result.outcome = Outcome::failure(product + L" " + widen(previous.version) + L" is already installed, which is newer than " +
                                              widen(manifest.product.version) + L". Uninstall it first to install this version.");
            log.line(result.outcome.message);
            return result;
        }
    }

    struct Planned {
        const FileEntry* entry;
        std::wstring destination;
    };
    std::vector<Planned> plan;
    std::vector<std::pair<std::wstring, std::uint64_t>> needs;
    std::uint64_t total = 0;
    for (const FileEntry& file : manifest.files) {
        if (selected[file.component]) {
            plan.push_back({&file, joinPath(environment.rootPath(file.root, productDirectory), file.path)});
            needs.emplace_back(plan.back().destination, file.size);
            total += file.size;
        }
    }
    if (Outcome space = checkSpace(needs); !space.ok) {
        result.outcome = space;
        log.line(space.message);
        return result;
    }

    std::vector<std::wstring> created;
    struct Placed {
        std::wstring destination;
        std::wstring backup; ///< the file this one replaced, moved aside; empty when there was none
        bool deferred = false; ///< replaced at the next restart
    };
    std::vector<Placed> placed;
    const auto rollback = [&]() {
        for (auto it = placed.rbegin(); it != placed.rend(); ++it) {
            if (it->deferred) {
                DeleteFileW((it->destination + kStaged).c_str()); // the pending replacement then finds nothing to move
                continue;
            }
            DeleteFileW(it->destination.c_str());
            if (!it->backup.empty()) {
                MoveFileExW(it->backup.c_str(), it->destination.c_str(), MOVEFILE_REPLACE_EXISTING);
            }
        }
        for (auto it = created.rbegin(); it != created.rend(); ++it) {
            RemoveDirectoryW(it->c_str());
        }
        log.line(L"Rolled back: nothing of this installation remains.");
    };
    const auto fail = [&](Outcome outcome) {
        log.line(outcome.message);
        rollback();
        result.outcome = std::move(outcome);
        return result;
    };

    for (const Planned& p : plan) {
        if (Outcome made = makeDirectories(parentOf(p.destination), created); !made.ok) {
            return fail(made);
        }
    }

    std::vector<std::uint8_t> expanded;
    std::uint64_t written = 0;
    for (const Planned& p : plan) {
        if (observer.cancelled()) {
            result.cancelled = true;
            return fail(Outcome::failure(L"The installation was cancelled."));
        }
        const FileEntry& file = *p.entry;
        observer.status(L"Installing " + widen(file.path));
        std::span<const std::uint8_t> bytes = payload.subspan(static_cast<std::size_t>(file.offset), static_cast<std::size_t>(file.storedSize));
        if (file.method == Method::Lzms) {
            if (Outcome expandedOk = decompress(bytes, file.size, expanded); !expandedOk.ok) {
                return fail(expandedOk);
            }
            bytes = expanded;
        }
        Digest digest{};
        if (!sha256(bytes, digest) || digest != file.sha256) {
            return fail(Outcome::failure(L"The installer's data for " + widen(file.path) + L" is damaged. Download the installer again."));
        }
        const std::wstring staged = p.destination + kStaged;
        if (Outcome staging = writeWhole(staged, bytes); !staging.ok) {
            return fail(staging);
        }
        Placed step{p.destination, std::wstring(), false};
        if (exists(p.destination)) {
            step.backup = p.destination + kAside;
            DeleteFileW(step.backup.c_str()); // a leftover of an earlier run
            for (;;) {
                if (MoveFileExW(p.destination.c_str(), step.backup.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                    break;
                }
                const DWORD error = GetLastError();
                if (!heldByAProgram(error)) {
                    DeleteFileW(staged.c_str());
                    return fail(systemFailure(L"Could not replace " + p.destination, error));
                }
                log.line(L"In use: " + p.destination);
                const InUse answer = observer.fileInUse(p.destination);
                if (answer == InUse::Retry) {
                    continue;
                }
                if (answer == InUse::Defer && !environment.testRoot &&
                    MoveFileExW(staged.c_str(), p.destination.c_str(), MOVEFILE_DELAY_UNTIL_REBOOT | MOVEFILE_REPLACE_EXISTING)) {
                    step.backup.clear();
                    step.deferred = true;
                    result.restartRequired = true;
                    log.line(L"Replaced at the next restart: " + p.destination);
                    break;
                }
                DeleteFileW(staged.c_str());
                result.cancelled = answer != InUse::Defer;
                return fail(Outcome::failure(L"Could not replace " + p.destination + L" while a program is using it."));
            }
        }
        if (!step.deferred) {
            if (!MoveFileExW(staged.c_str(), p.destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                const DWORD error = GetLastError();
                if (!step.backup.empty()) {
                    MoveFileExW(step.backup.c_str(), p.destination.c_str(), MOVEFILE_REPLACE_EXISTING);
                }
                DeleteFileW(staged.c_str());
                return fail(systemFailure(L"Could not place " + p.destination, error));
            }
        }
        placed.push_back(std::move(step));
        written += file.size;
        ++result.files;
        observer.progress(written, total);
    }

    // Everything is in place: the replaced files go, and so do the previous installation's files that
    // this version does not have.
    for (const Placed& step : placed) {
        if (!step.backup.empty()) {
            removeFile(environment, step.backup, result, log);
        }
    }
    std::vector<std::wstring> keptDirectories;
    if (hasPrevious) {
        std::set<std::wstring> current;
        for (const Planned& p : plan) {
            current.insert(upperPath(p.destination));
        }
        for (const RecordFile& old : previous.files) {
            const std::wstring path = previous.pathOf(old);
            if (current.count(upperPath(path)) == 0) {
                log.line(L"No longer part of the product: " + path);
                removeFile(environment, path, result, log);
            }
        }
        for (auto it = previous.createdDirectories.rbegin(); it != previous.createdDirectories.rend(); ++it) {
            if (!RemoveDirectoryW(it->c_str())) {
                keptDirectories.push_back(*it); // still in use by this version
            }
        }
        std::reverse(keptDirectories.begin(), keptDirectories.end());
        if (!samePath(previous.productRoot, productDirectory)) {
            DeleteFileW((previous.productRoot + L"\\" + kRecordFileName).c_str());
        }
        if (!previous.shortcut.empty() && inside(previous.shortcut, environment.startMenu) && endsWith(upperPath(previous.shortcut), L".LNK")) {
            DeleteFileW(previous.shortcut.c_str());
            if (!previous.shortcutDirectory.empty() && inside(previous.shortcutDirectory, environment.startMenu)) {
                RemoveDirectoryW(previous.shortcutDirectory.c_str());
            }
        }
    }

    // The Start menu shortcut, when the standalone application was installed.
    std::wstring shortcut;
    std::wstring shortcutDirectory;
    const auto application = std::find_if(manifest.files.begin(), manifest.files.end(), [&manifest](const FileEntry& file) {
        return !manifest.application.empty() && file.root == Root::Product && file.path == manifest.application;
    });
    if (application != manifest.files.end() && selected[application->component]) {
        const std::wstring folder = environment.startMenu + L"\\" + folderName(manifest.product.vendor, L"Vendor");
        std::vector<std::wstring> menuFolders;
        const bool folderExisted = isDirectory(folder);
        if (Outcome made = makeDirectories(folder, menuFolders); made.ok) {
            const std::wstring link = folder + L"\\" + folderName(manifest.product.name, L"Product") + L".lnk";
            if (Outcome linked = createShortcut(link, joinPath(productDirectory, manifest.application), productDirectory); linked.ok) {
                shortcut = link;
                if (!folderExisted) {
                    shortcutDirectory = folder;
                }
            } else {
                log.line(linked.message); // the product works without its shortcut
            }
        } else {
            log.line(made.message);
        }
    }

    InstallRecord record;
    record.productId = manifest.product.id;
    record.productName = manifest.product.name;
    record.vendor = manifest.product.vendor;
    record.version = manifest.product.version;
    record.vst3Root = environment.vst3Root;
    record.clapRoot = environment.clapRoot;
    record.productRoot = productDirectory;
    for (const Planned& p : plan) {
        record.files.push_back({p.entry->root, p.entry->size, p.entry->sha256, p.entry->path});
    }
    record.createdDirectories = keptDirectories;
    for (const std::wstring& directory : created) {
        if (std::none_of(keptDirectories.begin(), keptDirectories.end(), [&directory](const std::wstring& kept) { return samePath(kept, directory); })) {
            record.createdDirectories.push_back(directory);
        }
    }
    record.shortcut = shortcut;
    record.shortcutDirectory = shortcutDirectory;
    const std::string recordText = encodeRecord(record);
    const std::wstring recordPath = productDirectory + L"\\" + kRecordFileName;
    Outcome saved = writeWhole(recordPath + kStaged, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(recordText.data()), recordText.size()));
    if (saved.ok && !MoveFileExW((recordPath + kStaged).c_str(), recordPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        saved = systemFailure(L"Could not save the install record " + recordPath, GetLastError());
    }
    if (!saved.ok) {
        return fail(saved);
    }

    UninstallEntry entry;
    entry.displayName = product;
    entry.displayVersion = widen(manifest.product.version);
    entry.publisher = widen(manifest.product.vendor);
    entry.installLocation = productDirectory;
    const std::wstring uninstaller = joinPath(productDirectory, manifest.uninstaller);
    entry.uninstallString = L"\"" + uninstaller + L"\"";
    entry.quietUninstallString = entry.uninstallString + L" /quiet";
    entry.displayIcon = shortcut.empty() ? uninstaller : joinPath(productDirectory, manifest.application);
    entry.url = widen(manifest.product.url);
    entry.installDate = today();
    entry.estimatedSizeKb = static_cast<std::uint32_t>(std::min<std::uint64_t>((total + 1023) / 1024, 0xffffffffull));
    if (Outcome listed = registry.write(manifest.product.id, entry); !listed.ok) {
        // The files and the record are in place, and the uninstaller in the product folder still works;
        // only Settings > Apps does not list the product. Say so rather than undo a working installation.
        result.outcome = Outcome::failure(listed.message + L". " + product + L" is installed; run " + uninstaller + L" to remove it.", listed.code);
        log.line(result.outcome.message);
        return result;
    }
    log.line(L"Installed " + std::to_wstring(result.files) + L" files" + (result.restartRequired ? L"; a restart finishes the installation." : L"."));
    return result;
}

// ---- uninstall ---------------------------------------------------------------------------------------------

EngineResult uninstall(const Environment& environment, const std::wstring& productDirectory, Observer& observer, Log& log) {
    EngineResult result;
    InstallRecord record;
    if (Outcome read = readRecord(productDirectory, record); !read.ok) {
        result.outcome = read;
        log.line(read.message);
        return result;
    }
    if (!confined(environment, record, productDirectory)) {
        result.outcome = Outcome::failure(L"The install record in " + productDirectory + L" names folders other than this installation's; nothing was removed.");
        log.line(result.outcome.message);
        return result;
    }
    Registry registry;
    if (Outcome opened = environment.openRegistry(registry); !opened.ok) {
        result.outcome = opened;
        return result;
    }
    log.line(L"Uninstalling " + widen(record.productName) + L" " + widen(record.version) + L" from " + productDirectory);

    wchar_t selfPath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, selfPath, MAX_PATH);
    std::uint64_t total = 0;
    for (const RecordFile& file : record.files) {
        total += file.size;
    }
    std::uint64_t done = 0;
    for (const RecordFile& file : record.files) {
        if (observer.cancelled()) {
            result.cancelled = true;
            result.outcome = Outcome::failure(L"Uninstalling was cancelled; some files remain.");
            log.line(result.outcome.message);
            return result;
        }
        const std::wstring path = record.pathOf(file);
        observer.status(L"Removing " + widen(file.path));
        if (samePath(path, selfPath)) {
            removeFile(environment, path, result, log); // the running uninstaller: at the next restart
            continue;
        }
        for (;;) {
            if (DeleteFileW(path.c_str())) {
                ++result.files;
                break;
            }
            const DWORD error = GetLastError();
            if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
                break;
            }
            if (!heldByAProgram(error)) {
                log.line(L"Could not remove " + path + L": " + systemMessage(error));
                break;
            }
            const InUse answer = observer.fileInUse(path);
            if (answer == InUse::Retry) {
                continue;
            }
            if (answer == InUse::Defer) {
                removeFile(environment, path, result, log);
                break;
            }
            result.cancelled = true;
            result.outcome = Outcome::failure(L"Uninstalling stopped at " + path + L", which a program is using; some files remain.");
            log.line(result.outcome.message);
            return result;
        }
        done += file.size;
        observer.progress(done, total);
    }

    DeleteFileW((productDirectory + L"\\" + kRecordFileName).c_str());
    if (!record.shortcut.empty() && inside(record.shortcut, environment.startMenu) && endsWith(upperPath(record.shortcut), L".LNK")) {
        DeleteFileW(record.shortcut.c_str());
    }
    if (!record.shortcutDirectory.empty() && inside(record.shortcutDirectory, environment.startMenu)) {
        RemoveDirectoryW(record.shortcutDirectory.c_str());
    }
    // Only the directories the installation created, deepest first, and only when nothing else is in them.
    for (auto it = record.createdDirectories.rbegin(); it != record.createdDirectories.rend(); ++it) {
        RemoveDirectoryW(it->c_str());
    }

    UninstallEntry entry;
    bool found = false;
    if (registry.read(record.productId, entry, found).ok && found && (entry.installLocation.empty() || samePath(entry.installLocation, productDirectory))) {
        if (Outcome removed = registry.remove(record.productId); !removed.ok) {
            log.line(removed.message);
        }
    }
    log.line(L"Removed " + std::to_wstring(result.files) + L" files" + (result.restartRequired ? L"; a restart finishes removing the rest." : L"."));
    return result;
}

} // namespace keel::installer
