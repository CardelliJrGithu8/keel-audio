#pragma once

#include "payload.hpp"
#include "text.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// The install record (docs/INSTALLER.md §5): what an installation put where, written as UTF-8 text next
// to the uninstaller so a person can read it and the uninstaller removes exactly that and nothing else.
// An upgrade reads the previous record to remove the files the new version no longer has.

namespace keel::installer {

struct RecordFile {
    Root root = Root::Product;
    std::uint64_t size = 0;
    Digest sha256{};
    std::string path; ///< relative to its root, '/'-separated
};

struct InstallRecord {
    std::string productId;
    std::string productName;
    std::string vendor;
    std::string version;
    std::wstring vst3Root;
    std::wstring clapRoot;
    std::wstring productRoot;
    std::vector<RecordFile> files;
    /// Directories the installation created (parents first), removed on uninstall when empty.
    std::vector<std::wstring> createdDirectories;
    std::wstring shortcut;          ///< the Start menu shortcut, empty for none
    std::wstring shortcutDirectory; ///< the Start menu folder the installation created, empty when it existed

    [[nodiscard]] std::wstring rootOf(Root root) const;
    [[nodiscard]] std::wstring pathOf(const RecordFile& file) const;
};

inline constexpr wchar_t kRecordFileName[] = L"install-record.txt";

[[nodiscard]] std::string encodeRecord(const InstallRecord& record);
/// Reads a record strictly: an unknown line, an unsafe file path or a root that is not absolute is
/// refused, because an uninstaller acting on a damaged record deletes the wrong things.
[[nodiscard]] Outcome decodeRecord(std::string_view text, InstallRecord& record);

} // namespace keel::installer
