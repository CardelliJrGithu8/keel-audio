// The Setup program and the uninstaller in one executable (docs/INSTALLER.md §3). With a payload
// appended it installs; without one it uninstalls the installation whose record sits beside it. Quiet
// mode and a test root serve deployment tools and the tests; everything else is the wizard.
//
//   Setup.exe [/quiet] [/components=vst3,clap,app] [/log=<file>] [/allowdowngrade] [/root=<folder>]
//   Uninstall <Product>.exe [/quiet] [/log=<file>] [/root=<folder> /from=<product folder>]

#include "codec.hpp"
#include "engine.hpp"
#include "payload.hpp"
#include "wizard.hpp"

#include <algorithm>
#include <cwchar>
#include <cwctype>
#include <string>
#include <vector>

#include <windows.h>

#include <shellapi.h>

namespace {

using namespace keel::installer;

struct Arguments {
    bool quiet = false;
    bool elevated = false; ///< this process was started elevated by an earlier run of itself
    bool allowDowngrade = false;
    std::wstring components;
    std::wstring log;
    std::wstring root; ///< a test root
    std::wstring from; ///< the product folder to uninstall
    DWORD parent = 0;  ///< a process to wait for before uninstalling
};

[[nodiscard]] bool hasPrefix(const std::wstring& text, std::wstring_view prefix, std::wstring& value) {
    if (text.size() < prefix.size() || _wcsnicmp(text.c_str(), prefix.data(), prefix.size()) != 0) {
        return false;
    }
    value = text.substr(prefix.size());
    return true;
}

/// A path as Windows writes it: absolute, with backslashes and no trailing separator. A deployment script
/// may pass "C:/Deploy/root/"; the install record and every comparison expect "C:\Deploy\root".
[[nodiscard]] std::wstring fullPath(const std::wstring& path) {
    DWORD size = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
    if (size == 0) {
        return path;
    }
    std::wstring out(size, L'\0');
    size = GetFullPathNameW(path.c_str(), size, out.data(), nullptr);
    out.resize(size);
    while (out.size() > 3 && out.back() == L'\\') {
        out.pop_back();
    }
    return out;
}

[[nodiscard]] bool parse(Arguments& args, std::wstring& problem) {
    int count = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &count);
    if (argv == nullptr) {
        problem = L"Could not read the command line.";
        return false;
    }
    bool ok = true;
    for (int i = 1; i < count && ok; ++i) {
        const std::wstring argument = argv[i];
        std::wstring value;
        if (_wcsicmp(argument.c_str(), L"/quiet") == 0 || _wcsicmp(argument.c_str(), L"/q") == 0) {
            args.quiet = true;
        } else if (_wcsicmp(argument.c_str(), L"/elevated") == 0) {
            args.elevated = true;
        } else if (_wcsicmp(argument.c_str(), L"/allowdowngrade") == 0) {
            args.allowDowngrade = true;
        } else if (hasPrefix(argument, L"/components=", value)) {
            args.components = value;
        } else if (hasPrefix(argument, L"/log=", value)) {
            args.log = value;
        } else if (hasPrefix(argument, L"/root=", value)) {
            args.root = value;
        } else if (hasPrefix(argument, L"/from=", value)) {
            args.from = value;
        } else if (hasPrefix(argument, L"/parent=", value)) {
            args.parent = static_cast<DWORD>(wcstoul(value.c_str(), nullptr, 10));
        } else {
            problem = L"Unknown option: " + argument;
            ok = false;
        }
    }
    LocalFree(argv);
    for (std::wstring* path : {&args.log, &args.root, &args.from}) {
        if (ok && !path->empty()) {
            *path = fullPath(*path);
        }
    }
    return ok;
}

/// One argument as CommandLineToArgvW reads it back: quoted, with backslashes before a quote doubled.
[[nodiscard]] std::wstring quoted(const std::wstring& argument) {
    std::wstring out = L"\"";
    std::size_t backslashes = 0;
    for (const wchar_t c : argument) {
        if (c == L'\\') {
            ++backslashes;
            continue;
        }
        out.append(c == L'"' ? backslashes * 2 + 1 : backslashes, L'\\');
        backslashes = 0;
        out.push_back(c);
    }
    out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}

[[nodiscard]] std::wstring commandLineOf(const Arguments& args) {
    std::wstring line;
    const auto add = [&line](const std::wstring& part) {
        if (!line.empty()) {
            line.push_back(L' ');
        }
        line += part;
    };
    if (args.quiet) {
        add(L"/quiet");
    }
    if (args.allowDowngrade) {
        add(L"/allowdowngrade");
    }
    if (!args.components.empty()) {
        add(quoted(L"/components=" + args.components));
    }
    if (!args.log.empty()) {
        add(quoted(L"/log=" + args.log));
    }
    if (!args.root.empty()) {
        add(quoted(L"/root=" + args.root));
    }
    if (!args.from.empty()) {
        add(quoted(L"/from=" + args.from));
    }
    return line;
}

[[nodiscard]] std::wstring ownPath() {
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (length < path.size()) {
            path.resize(length);
            return path;
        }
        path.resize(path.size() * 2);
    }
}

[[nodiscard]] std::wstring parentOf(const std::wstring& path) {
    const std::size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

[[nodiscard]] bool elevated() noexcept {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return false;
    }
    TOKEN_ELEVATION elevation{};
    DWORD size = sizeof elevation;
    const BOOL ok = GetTokenInformation(token, TokenElevation, &elevation, sizeof elevation, &size);
    CloseHandle(token);
    return ok && elevation.TokenIsElevated != 0;
}

/// Starts this program again with administrator rights, asking through UAC, and waits for its answer.
[[nodiscard]] int relaunchElevated(const Arguments& args) {
    const std::wstring file = ownPath();
    const std::wstring parameters = commandLineOf(args) + L" /elevated";
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof info;
    info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    info.lpVerb = L"runas";
    info.lpFile = file.c_str();
    info.lpParameters = parameters.c_str();
    info.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&info)) {
        return GetLastError() == ERROR_CANCELLED ? kExitCancelled : kExitFailure;
    }
    WaitForSingleObject(info.hProcess, INFINITE);
    DWORD code = static_cast<DWORD>(kExitFailure);
    GetExitCodeProcess(info.hProcess, &code);
    CloseHandle(info.hProcess);
    return static_cast<int>(code);
}

[[nodiscard]] std::wstring temporaryFolder() {
    wchar_t temp[MAX_PATH + 1]{};
    const DWORD length = GetTempPathW(MAX_PATH + 1, temp);
    return std::wstring(temp, length);
}

/// The log's default place: beside the test root, or the temporary folder on a machine.
[[nodiscard]] std::wstring logPath(const Arguments& args, const std::string& product, const wchar_t* what) {
    if (!args.log.empty()) {
        return args.log;
    }
    const std::wstring name = folderName(product, L"Product") + L" " + what + L".log";
    return args.root.empty() ? temporaryFolder() + name : args.root + L"\\" + name;
}

/// A Setup program's own image, mapped read-only: the payload is read in place, never copied to disk.
class MappedImage {
public:
    ~MappedImage() {
        if (view_ != nullptr) {
            UnmapViewOfFile(view_);
        }
        if (mapping_ != nullptr) {
            CloseHandle(mapping_);
        }
        if (file_ != INVALID_HANDLE_VALUE) {
            CloseHandle(file_);
        }
    }
    [[nodiscard]] bool open(const std::wstring& path) {
        file_ = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        LARGE_INTEGER size{};
        if (file_ == INVALID_HANDLE_VALUE || !GetFileSizeEx(file_, &size) || size.QuadPart <= 0) {
            return false;
        }
        size_ = static_cast<std::size_t>(size.QuadPart);
        mapping_ = CreateFileMappingW(file_, nullptr, PAGE_READONLY, 0, 0, nullptr);
        view_ = mapping_ != nullptr ? MapViewOfFile(mapping_, FILE_MAP_READ, 0, 0, 0) : nullptr;
        return view_ != nullptr;
    }
    [[nodiscard]] std::span<const std::uint8_t> bytes() const noexcept { return {static_cast<const std::uint8_t*>(view_), size_}; }

private:
    HANDLE file_ = INVALID_HANDLE_VALUE;
    HANDLE mapping_ = nullptr;
    void* view_ = nullptr;
    std::size_t size_ = 0;
};

/// Quiet mode's answer to a held file: wait for the program a few times, then finish the file after a
/// restart on a machine (exit code 3010), or give up under a test root.
class QuietObserver final : public Observer {
public:
    explicit QuietObserver(bool machine) noexcept : machine_(machine) {}
    InUse fileInUse(std::wstring_view path) override {
        if (path != lastPath_) {
            lastPath_ = std::wstring(path);
            attempts_ = 0;
        }
        if (++attempts_ <= 3) {
            Sleep(2000);
            return InUse::Retry;
        }
        return machine_ ? InUse::Defer : InUse::Cancel;
    }

private:
    bool machine_;
    std::wstring lastPath_;
    int attempts_ = 0;
};

int fail(const Arguments& args, const std::wstring& message, int code = kExitFailure) {
    if (!args.quiet) {
        showError(message);
    }
    return code;
}

int runInstaller(const Arguments& args, std::span<const std::uint8_t> image, const PayloadLocation& location) {
    const std::span<const std::uint8_t> payload = image.subspan(static_cast<std::size_t>(location.offset), static_cast<std::size_t>(location.size));
    Digest digest{};
    if (!sha256(payload, digest) || digest != location.sha256) {
        return fail(args, L"This installer is damaged. Download it again.");
    }
    Manifest manifest;
    if (const Outcome decoded = decodeManifest(payload, manifest); !decoded.ok) {
        return fail(args, decoded.message);
    }
    Environment environment;
    if (!args.root.empty()) {
        environment = Environment::underRoot(args.root);
    } else {
        if (!elevated()) {
            if (args.elevated) {
                return fail(args, L"Setup could not get administrator rights, which installing for every user of this computer needs.");
            }
            return relaunchElevated(args);
        }
        if (const Outcome found = Environment::forMachine(environment); !found.ok) {
            return fail(args, found.message);
        }
    }
    Log log(logPath(args, manifest.product.name, L"install"));
    std::vector<bool> selected = defaultSelection(manifest);
    if (!args.components.empty()) {
        std::fill(selected.begin(), selected.end(), false);
        std::size_t start = 0;
        while (start <= args.components.size()) {
            std::size_t comma = args.components.find(L',', start);
            if (comma == std::wstring::npos) {
                comma = args.components.size();
            }
            const std::string id = narrow(args.components.substr(start, comma - start));
            bool known = false;
            for (std::size_t i = 0; i < manifest.components.size(); ++i) {
                if (manifest.components[i].id == id) {
                    selected[i] = true;
                    known = true;
                }
            }
            if (!known && !id.empty()) {
                log.line(L"Unknown component: " + widen(id));
                return fail(args, L"Unknown component: " + widen(id), kExitUsage);
            }
            start = comma + 1;
        }
    }
    if (args.quiet) {
        QuietObserver observer(!environment.testRoot);
        return exitCodeOf(install(environment, manifest, payload, selected, args.allowDowngrade, observer, log));
    }
    return runInstallWizard(manifest, payload, environment, std::move(selected), args.allowDowngrade, log);
}

/// A running uninstaller cannot remove its own file, so on a machine a copy in the temporary folder does
/// the work, the way deployment tools expect a self-removing uninstaller to behave.
[[nodiscard]] int relaunchFromTemporaryCopy(const Arguments& args, const std::wstring& productDirectory) {
    const std::wstring folder = temporaryFolder() + L"keel-uninstall-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    if (!CreateDirectoryW(folder.c_str(), nullptr)) {
        return fail(args, systemFailure(L"Could not prepare the uninstaller", GetLastError()).message);
    }
    const std::wstring copy = folder + L"\\uninstall.exe";
    if (!CopyFileW(ownPath().c_str(), copy.c_str(), TRUE)) {
        return fail(args, systemFailure(L"Could not prepare the uninstaller", GetLastError()).message);
    }
    Arguments forwarded = args;
    forwarded.from = productDirectory;
    std::wstring command = quoted(copy) + L" " + commandLineOf(forwarded) + L" /parent=" + std::to_wstring(GetCurrentProcessId());
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(copy.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, folder.c_str(), &startup, &process)) {
        return fail(args, systemFailure(L"Could not start the uninstaller", GetLastError()).message);
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return kExitSuccess;
}

int runUninstaller(const Arguments& args) {
    const std::wstring self = ownPath();
    const std::wstring productDirectory = !args.from.empty() ? args.from : parentOf(self);
    Environment environment;
    if (!args.root.empty()) {
        environment = Environment::underRoot(args.root);
    } else {
        if (!elevated()) {
            if (args.elevated) {
                return fail(args, L"The uninstaller could not get administrator rights, which removing a program installed for every user needs.");
            }
            return relaunchElevated(args);
        }
        if (const Outcome found = Environment::forMachine(environment); !found.ok) {
            return fail(args, found.message);
        }
        if (args.from.empty()) {
            return relaunchFromTemporaryCopy(args, productDirectory);
        }
    }
    if (args.parent != 0) {
        if (const HANDLE parent = OpenProcess(SYNCHRONIZE, FALSE, args.parent); parent != nullptr) {
            WaitForSingleObject(parent, 30000);
            CloseHandle(parent);
        }
    }
    InstallRecord record;
    if (const Outcome read = readRecord(productDirectory, record); !read.ok) {
        return fail(args, L"Nothing to uninstall in " + productDirectory + L": " + read.message);
    }
    Log log(logPath(args, record.productName, L"uninstall"));
    int code = kExitSuccess;
    if (args.quiet) {
        QuietObserver observer(!environment.testRoot);
        code = exitCodeOf(uninstall(environment, productDirectory, observer, log));
    } else {
        code = runUninstallWizard(record, productDirectory, environment, log);
    }
    if (args.parent != 0 && args.root.empty()) {
        // The temporary copy that did the work goes at the next restart, with its folder.
        const std::wstring folder = parentOf(self);
        MoveFileExW(self.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
        MoveFileExW(folder.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
    }
    return code;
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    // System DLLs load from System32 only: a Setup program runs from a Downloads folder, where a DLL
    // planted beside it would otherwise load first, with the rights the installation was given.
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    Arguments args;
    std::wstring problem;
    if (!parse(args, problem)) {
        return fail(args, problem + L"\n\nOptions: /quiet /components=<ids> /log=<file> /allowdowngrade", kExitUsage);
    }
    MappedImage image;
    if (!image.open(ownPath())) {
        return fail(args, L"Setup could not read its own file.");
    }
    PayloadLocation location;
    bool found = false;
    const Outcome located = locatePayload(image.bytes(), location, found);
    if (found) {
        if (!located.ok) {
            return fail(args, located.message);
        }
        return runInstaller(args, image.bytes(), location);
    }
    return runUninstaller(args);
}
