#pragma once

#include "text.hpp"

#include <cstdint>
#include <string>
#include <string_view>

// The uninstall entry Windows lists under Settings > Apps (docs/INSTALLER.md §4): written under
// HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\<product id> in the 64-bit view, or, when
// the installer runs under a test root, in a private registry hive file (RegLoadAppKey) that no other
// program sees, so the same calls are tested without touching the machine.

namespace keel::installer {

struct UninstallEntry {
    std::wstring displayName;
    std::wstring displayVersion;
    std::wstring publisher;
    std::wstring installLocation;
    std::wstring uninstallString;
    std::wstring quietUninstallString;
    std::wstring displayIcon;
    std::wstring url;
    std::wstring installDate; ///< yyyymmdd
    std::uint32_t estimatedSizeKb = 0;
};

class Registry {
public:
    Registry() = default;
    ~Registry();
    Registry(const Registry&) = delete;
    Registry& operator=(const Registry&) = delete;

    /// The machine's uninstall entries (HKLM, 64-bit view); writing needs elevation.
    [[nodiscard]] static Outcome openMachine(Registry& registry);
    /// A private hive file, created when missing: the test root's registry.
    [[nodiscard]] static Outcome openHive(const std::wstring& file, Registry& registry);

    [[nodiscard]] Outcome write(std::string_view productId, const UninstallEntry& entry);
    /// Reads `productId`'s entry; `found` is false, and the outcome a success, when there is none.
    [[nodiscard]] Outcome read(std::string_view productId, UninstallEntry& entry, bool& found);
    /// Removes `productId`'s entry; an entry that is not there is already removed.
    [[nodiscard]] Outcome remove(std::string_view productId);

private:
    void close() noexcept;

    void* root_ = nullptr;   ///< HKEY
    bool owned_ = false;     ///< a hive this object loaded, closed (and so unloaded) with it
    unsigned long view_ = 0; ///< KEY_WOW64_64KEY for the machine's registry
};

/// The entry's key name for a product id: the id with backslashes and control characters replaced.
[[nodiscard]] std::wstring uninstallKeyName(std::string_view productId);

} // namespace keel::installer
