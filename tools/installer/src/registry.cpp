#include "registry.hpp"

#include <cwchar>

#include <windows.h>

namespace keel::installer {
namespace {

constexpr wchar_t kUninstallPath[] = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\";

[[nodiscard]] Outcome setText(HKEY key, const wchar_t* name, const std::wstring& value) {
    const DWORD bytes = static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t));
    const LSTATUS status = RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()), bytes);
    return status == ERROR_SUCCESS ? Outcome::success() : systemFailure(std::wstring(L"Could not write the uninstall entry's ") + name, static_cast<unsigned long>(status));
}

[[nodiscard]] Outcome setNumber(HKEY key, const wchar_t* name, DWORD value) {
    const LSTATUS status = RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof value);
    return status == ERROR_SUCCESS ? Outcome::success() : systemFailure(std::wstring(L"Could not write the uninstall entry's ") + name, static_cast<unsigned long>(status));
}

[[nodiscard]] std::wstring getText(HKEY key, const wchar_t* name) {
    DWORD bytes = 0;
    if (RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ, nullptr, nullptr, &bytes) != ERROR_SUCCESS || bytes < sizeof(wchar_t)) {
        return {};
    }
    std::wstring value(bytes / sizeof(wchar_t), L'\0');
    if (RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ, nullptr, value.data(), &bytes) != ERROR_SUCCESS) {
        return {};
    }
    value.resize(wcsnlen(value.c_str(), value.size()));
    return value;
}

} // namespace

std::wstring uninstallKeyName(std::string_view productId) {
    std::wstring name = widen(productId);
    for (wchar_t& c : name) {
        if (c == L'\\' || c < 0x20) {
            c = L'_';
        }
    }
    return name.empty() ? std::wstring(L"_") : name;
}

Registry::~Registry() { close(); }

void Registry::close() noexcept {
    if (owned_ && root_ != nullptr) {
        RegCloseKey(static_cast<HKEY>(root_));
    }
    root_ = nullptr;
    owned_ = false;
}

Outcome Registry::openMachine(Registry& registry) {
    registry.close();
    registry.root_ = HKEY_LOCAL_MACHINE;
    registry.owned_ = false;
    registry.view_ = KEY_WOW64_64KEY;
    return Outcome::success();
}

Outcome Registry::openHive(const std::wstring& file, Registry& registry) {
    registry.close();
    HKEY key = nullptr;
    const LSTATUS status = RegLoadAppKeyW(file.c_str(), &key, KEY_ALL_ACCESS, 0, 0);
    if (status != ERROR_SUCCESS) {
        return systemFailure(L"Could not open the test registry hive " + file, static_cast<unsigned long>(status));
    }
    registry.root_ = key;
    registry.owned_ = true;
    registry.view_ = 0;
    return Outcome::success();
}

Outcome Registry::write(std::string_view productId, const UninstallEntry& entry) {
    const std::wstring path = std::wstring(kUninstallPath) + uninstallKeyName(productId);
    HKEY key = nullptr;
    const LSTATUS status = RegCreateKeyExW(static_cast<HKEY>(root_), path.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE,
                                           KEY_WRITE | view_, nullptr, &key, nullptr);
    if (status != ERROR_SUCCESS) {
        return systemFailure(L"Could not create the uninstall entry", static_cast<unsigned long>(status));
    }
    Outcome outcome = setText(key, L"DisplayName", entry.displayName);
    const auto then = [&outcome](Outcome next) {
        if (outcome.ok) {
            outcome = std::move(next);
        }
    };
    then(setText(key, L"DisplayVersion", entry.displayVersion));
    then(setText(key, L"Publisher", entry.publisher));
    then(setText(key, L"InstallLocation", entry.installLocation));
    then(setText(key, L"UninstallString", entry.uninstallString));
    then(setText(key, L"QuietUninstallString", entry.quietUninstallString));
    then(setText(key, L"DisplayIcon", entry.displayIcon));
    then(setText(key, L"InstallDate", entry.installDate));
    if (!entry.url.empty()) {
        then(setText(key, L"URLInfoAbout", entry.url));
    }
    then(setNumber(key, L"EstimatedSize", entry.estimatedSizeKb));
    // There is nothing to modify or repair short of running the installer again.
    then(setNumber(key, L"NoModify", 1));
    then(setNumber(key, L"NoRepair", 1));
    RegCloseKey(key);
    return outcome;
}

Outcome Registry::read(std::string_view productId, UninstallEntry& entry, bool& found) {
    found = false;
    const std::wstring path = std::wstring(kUninstallPath) + uninstallKeyName(productId);
    HKEY key = nullptr;
    const LSTATUS status = RegOpenKeyExW(static_cast<HKEY>(root_), path.c_str(), 0, KEY_READ | view_, &key);
    if (status == ERROR_FILE_NOT_FOUND) {
        return Outcome::success();
    }
    if (status != ERROR_SUCCESS) {
        return systemFailure(L"Could not read the uninstall entry", static_cast<unsigned long>(status));
    }
    entry.displayName = getText(key, L"DisplayName");
    entry.displayVersion = getText(key, L"DisplayVersion");
    entry.publisher = getText(key, L"Publisher");
    entry.installLocation = getText(key, L"InstallLocation");
    entry.uninstallString = getText(key, L"UninstallString");
    entry.quietUninstallString = getText(key, L"QuietUninstallString");
    entry.displayIcon = getText(key, L"DisplayIcon");
    entry.url = getText(key, L"URLInfoAbout");
    entry.installDate = getText(key, L"InstallDate");
    DWORD size = 0;
    DWORD bytes = sizeof size;
    entry.estimatedSizeKb = RegGetValueW(key, nullptr, L"EstimatedSize", RRF_RT_REG_DWORD, nullptr, &size, &bytes) == ERROR_SUCCESS ? size : 0;
    RegCloseKey(key);
    found = true;
    return Outcome::success();
}

Outcome Registry::remove(std::string_view productId) {
    const std::wstring path = std::wstring(kUninstallPath) + uninstallKeyName(productId);
    const LSTATUS status = RegDeleteKeyExW(static_cast<HKEY>(root_), path.c_str(), view_, 0);
    if (status == ERROR_SUCCESS || status == ERROR_FILE_NOT_FOUND) {
        return Outcome::success();
    }
    return systemFailure(L"Could not remove the uninstall entry", static_cast<unsigned long>(status));
}

} // namespace keel::installer
