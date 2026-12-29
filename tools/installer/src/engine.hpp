#pragma once

#include "payload.hpp"
#include "record.hpp"
#include "registry.hpp"
#include "text.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The installer's engine (docs/INSTALLER.md §4-6): installing a payload, upgrading a previous
// installation and uninstalling one, with no window of its own. The wizard and the quiet mode both
// drive it through an Observer, and the tests drive it under a test root.

namespace keel::installer {

/// Where an installation goes. On a machine: the known folders, the machine's registry, and a restart
/// to finish replacing a file a running host still holds. Under a test root: every folder below the
/// root, a private registry hive, and no restarts, so installing, upgrading and uninstalling run in
/// tests without elevation and without touching the machine.
struct Environment {
    std::wstring vst3Root;
    std::wstring clapRoot;
    std::wstring programFiles;
    std::wstring startMenu; ///< the all-users Start menu's Programs folder
    std::wstring hive;      ///< a test root's registry hive; empty on a machine
    bool testRoot = false;

    [[nodiscard]] static Outcome forMachine(Environment& environment);
    [[nodiscard]] static Environment underRoot(const std::wstring& root);
    /// %ProgramFiles%\<vendor>\<product name>.
    [[nodiscard]] std::wstring productDirectory(const ProductInfo& product) const;
    [[nodiscard]] std::wstring rootPath(Root root, const std::wstring& productDirectory) const;
    [[nodiscard]] Outcome openRegistry(Registry& registry) const;
};

/// A plain UTF-8 log with one timestamped line per step: the file a failure message points a person at.
class Log {
public:
    Log() = default;
    explicit Log(const std::wstring& path);
    ~Log();
    Log(const Log&) = delete;
    Log& operator=(const Log&) = delete;

    void line(std::wstring_view text);
    [[nodiscard]] const std::wstring& path() const noexcept { return path_; }

private:
    void* file_ = nullptr; ///< HANDLE
    std::wstring path_;
};

enum class InUse : std::uint8_t {
    Retry,  ///< the person closed the program holding the file
    Defer,  ///< finish the file at the next restart (a machine installation only)
    Cancel, ///< stop; an installation rolls back
};

/// What the engine reports while it works, and what it asks when a file is held by a running program
/// (a host with the plug-in loaded). The wizard answers from its window; the quiet mode retries a few
/// times and then defers.
class Observer {
public:
    virtual ~Observer() = default;
    virtual void status(std::wstring_view text) { static_cast<void>(text); }
    virtual void progress(std::uint64_t done, std::uint64_t total) {
        static_cast<void>(done);
        static_cast<void>(total);
    }
    [[nodiscard]] virtual bool cancelled() { return false; }
    [[nodiscard]] virtual InUse fileInUse(std::wstring_view path) {
        static_cast<void>(path);
        return InUse::Cancel;
    }
};

struct EngineResult {
    Outcome outcome;
    bool cancelled = false;       ///< the person stopped it; an installation rolled back
    bool newerInstalled = false;  ///< refused: the installed version is newer
    bool restartRequired = false; ///< a file is replaced or removed at the next restart
    std::uint32_t files = 0;      ///< files written or removed
};

/// The components a person gets without choosing: the required ones and those selected by default.
[[nodiscard]] std::vector<bool> defaultSelection(const Manifest& manifest);
[[nodiscard]] std::uint64_t requiredBytes(const Manifest& manifest, const std::vector<bool>& selected);

/// Installs `manifest`'s selected components from `payload`. Every file is checked against its hash
/// before it reaches its destination, replaced atomically, and the whole installation rolls back on a
/// failure or a cancellation. A previous installation of the product is upgraded: its files that the
/// new one does not have are removed. A newer installed version is refused unless `allowDowngrade`.
[[nodiscard]] EngineResult install(const Environment& environment, const Manifest& manifest, std::span<const std::uint8_t> payload,
                                   std::vector<bool> selected, bool allowDowngrade, Observer& observer, Log& log);

/// Removes what the record in `productDirectory` lists, and nothing else: files, then the directories
/// the installation created when they are empty, the shortcut and the uninstall entry. A person's
/// presets and settings live elsewhere and are never touched.
[[nodiscard]] EngineResult uninstall(const Environment& environment, const std::wstring& productDirectory, Observer& observer, Log& log);

[[nodiscard]] Outcome readRecord(const std::wstring& productDirectory, InstallRecord& record);

} // namespace keel::installer
