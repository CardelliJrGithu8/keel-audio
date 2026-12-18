#include "record.hpp"

#include <charconv>

namespace keel::installer {
namespace {

constexpr std::string_view kHeader = "keel-install-record 1";

[[nodiscard]] const char* rootName(Root root) noexcept {
    switch (root) {
    case Root::Vst3:
        return "vst3";
    case Root::Clap:
        return "clap";
    case Root::Product:
        return "product";
    }
    return "product";
}

[[nodiscard]] bool rootFromName(std::string_view name, Root& root) noexcept {
    if (name == "vst3") {
        root = Root::Vst3;
    } else if (name == "clap") {
        root = Root::Clap;
    } else if (name == "product") {
        root = Root::Product;
    } else {
        return false;
    }
    return true;
}

/// One line's value: control characters would end or corrupt the line, so they become spaces.
[[nodiscard]] std::string lineValue(std::string_view value) {
    std::string out(value);
    for (char& c : out) {
        if (static_cast<unsigned char>(c) < 0x20) {
            c = ' ';
        }
    }
    return out;
}

[[nodiscard]] bool absolute(std::wstring_view path) noexcept {
    const bool drive = path.size() >= 3 && ((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z')) &&
                       path[1] == L':' && path[2] == L'\\';
    const bool unc = path.size() >= 3 && path[0] == L'\\' && path[1] == L'\\';
    return (drive || unc) && path.find(L"\\..\\") == std::wstring_view::npos && path.find(L'\n') == std::wstring_view::npos;
}

[[nodiscard]] Outcome damaged(std::string_view line) {
    return Outcome::failure(L"The install record is damaged at: " + widen(line.substr(0, 120)));
}

/// Splits "key rest" at the first space.
[[nodiscard]] std::string_view headWord(std::string_view& line) noexcept {
    const std::size_t space = line.find(' ');
    const std::string_view word = line.substr(0, space);
    line = space == std::string_view::npos ? std::string_view() : line.substr(space + 1);
    return word;
}

} // namespace

std::wstring InstallRecord::rootOf(Root root) const {
    switch (root) {
    case Root::Vst3:
        return vst3Root;
    case Root::Clap:
        return clapRoot;
    case Root::Product:
        return productRoot;
    }
    return productRoot;
}

std::wstring InstallRecord::pathOf(const RecordFile& file) const { return joinPath(rootOf(file.root), file.path); }

std::string encodeRecord(const InstallRecord& record) {
    std::string out(kHeader);
    out += '\n';
    const auto line = [&out](std::string_view key, std::string_view value) {
        out += key;
        out += ' ';
        out += lineValue(value);
        out += '\n';
    };
    line("product", record.productId);
    line("name", record.productName);
    line("vendor", record.vendor);
    line("version", record.version);
    // Only the roots the record has: an empty root line would be a line decodeRecord refuses.
    const auto root = [&line](std::string_view key, const std::wstring& path) {
        if (!path.empty()) {
            line(key, narrow(path));
        }
    };
    root("root vst3", record.vst3Root);
    root("root clap", record.clapRoot);
    root("root product", record.productRoot);
    for (const RecordFile& file : record.files) {
        out += "file ";
        out += rootName(file.root);
        out += ' ';
        out += std::to_string(file.size);
        out += ' ';
        out += hexOf(file.sha256);
        out += ' ';
        out += lineValue(file.path);
        out += '\n';
    }
    for (const std::wstring& directory : record.createdDirectories) {
        line("directory", narrow(directory));
    }
    if (!record.shortcut.empty()) {
        line("shortcut", narrow(record.shortcut));
    }
    if (!record.shortcutDirectory.empty()) {
        line("shortcut-directory", narrow(record.shortcutDirectory));
    }
    return out;
}

Outcome decodeRecord(std::string_view text, InstallRecord& record) {
    InstallRecord r;
    bool header = false;
    std::size_t start = 0;
    while (start < text.size()) {
        std::size_t end = text.find('\n', start);
        if (end == std::string_view::npos) {
            end = text.size();
        }
        std::string_view line = text.substr(start, end - start);
        start = end + 1;
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        if (line.empty()) {
            continue;
        }
        if (!header) {
            if (line != kHeader) {
                return Outcome::failure(L"This is not an install record Keel's uninstaller can read.");
            }
            header = true;
            continue;
        }
        const std::string_view whole = line;
        const std::string_view key = headWord(line);
        if (key == "product") {
            r.productId = std::string(line);
        } else if (key == "name") {
            r.productName = std::string(line);
        } else if (key == "vendor") {
            r.vendor = std::string(line);
        } else if (key == "version") {
            r.version = std::string(line);
        } else if (key == "root") {
            Root root{};
            if (!rootFromName(headWord(line), root)) {
                return damaged(whole);
            }
            const std::wstring path = widen(line);
            if (!absolute(path)) {
                return damaged(whole);
            }
            (root == Root::Vst3 ? r.vst3Root : root == Root::Clap ? r.clapRoot : r.productRoot) = path;
        } else if (key == "file") {
            RecordFile file;
            if (!rootFromName(headWord(line), file.root)) {
                return damaged(whole);
            }
            const std::string_view size = headWord(line);
            const auto parsed = std::from_chars(size.data(), size.data() + size.size(), file.size);
            if (parsed.ec != std::errc() || parsed.ptr != size.data() + size.size() || !parseHex(headWord(line), file.sha256) ||
                !isSafeRelativePath(line)) {
                return damaged(whole);
            }
            file.path = std::string(line);
            r.files.push_back(std::move(file));
        } else if (key == "directory" || key == "shortcut" || key == "shortcut-directory") {
            const std::wstring path = widen(line);
            if (!absolute(path)) {
                return damaged(whole);
            }
            if (key == "directory") {
                r.createdDirectories.push_back(path);
            } else if (key == "shortcut") {
                r.shortcut = path;
            } else {
                r.shortcutDirectory = path;
            }
        } else {
            return damaged(whole);
        }
    }
    if (!header || r.productId.empty() || r.productRoot.empty()) {
        return Outcome::failure(L"The install record is incomplete.");
    }
    for (const RecordFile& file : r.files) {
        if (r.rootOf(file.root).empty()) {
            return Outcome::failure(L"The install record names a file under a folder it does not record.");
        }
    }
    record = std::move(r);
    return Outcome::success();
}

} // namespace keel::installer
