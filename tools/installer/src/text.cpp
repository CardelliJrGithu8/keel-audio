#include "text.hpp"

#include <algorithm>
#include <cwctype>

#include <windows.h>

namespace keel::installer {

std::wstring widen(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (size <= 0) {
        return {};
    }
    std::wstring out(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), size);
    return out;
}

std::string narrow(std::wstring_view utf16) {
    if (utf16.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(CP_UTF8, 0, utf16.data(), static_cast<int>(utf16.size()), nullptr, 0, nullptr, nullptr);
    if (size <= 0) {
        return {};
    }
    std::string out(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, utf16.data(), static_cast<int>(utf16.size()), out.data(), size, nullptr, nullptr);
    return out;
}

std::wstring systemMessage(unsigned long code) {
    wchar_t* buffer = nullptr;
    const DWORD length = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                                        nullptr, code, 0, reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    std::wstring text = length > 0 && buffer != nullptr ? std::wstring(buffer, length) : std::wstring(L"error ") + std::to_wstring(code);
    if (buffer != nullptr) {
        LocalFree(buffer);
    }
    while (!text.empty() && (text.back() == L'\n' || text.back() == L'\r' || text.back() == L' ' || text.back() == L'.')) {
        text.pop_back();
    }
    return text;
}

Outcome systemFailure(std::wstring_view what, unsigned long code) {
    return Outcome::failure(std::wstring(what) + L": " + systemMessage(code), code);
}

namespace {

[[nodiscard]] constexpr char upper(char c) noexcept { return c >= 'a' && c <= 'z' ? static_cast<char>(c - ('a' - 'A')) : c; }

/// `text` equals the upper-case ASCII `name`, ignoring the case of `text`.
[[nodiscard]] bool equalsUpper(std::string_view text, std::string_view name) noexcept {
    return text.size() == name.size() && std::equal(text.begin(), text.end(), name.begin(), [](char a, char b) { return upper(a) == b; });
}

[[nodiscard]] bool reservedDeviceName(std::string_view segment) noexcept {
    // A device name stays reserved with any extension ("NUL.txt"), so only the part before the first dot counts.
    const std::string_view stem = segment.substr(0, segment.find('.'));
    if (equalsUpper(stem, "CON") || equalsUpper(stem, "PRN") || equalsUpper(stem, "AUX") || equalsUpper(stem, "NUL")) {
        return true;
    }
    return stem.size() == 4 && (equalsUpper(stem.substr(0, 3), "COM") || equalsUpper(stem.substr(0, 3), "LPT")) && stem[3] >= '1' &&
           stem[3] <= '9';
}

} // namespace

bool isSafeRelativePath(std::string_view path) noexcept {
    if (path.empty() || path.size() > 1024 || path.front() == '/' || path.back() == '/') {
        return false;
    }
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t slash = path.find('/', start);
        const std::string_view segment = path.substr(start, slash == std::string_view::npos ? std::string_view::npos : slash - start);
        if (segment.empty() || segment == "." || segment == ".." || segment.size() > 255) {
            return false;
        }
        for (const char c : segment) {
            const auto u = static_cast<unsigned char>(c);
            if (u < 0x20 || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
                return false;
            }
        }
        if (segment.back() == '.' || segment.back() == ' ' || reservedDeviceName(segment)) {
            return false;
        }
        if (slash == std::string_view::npos) {
            break;
        }
        start = slash + 1;
    }
    return true;
}

std::wstring folderName(std::string_view name, std::wstring_view fallback) {
    std::string cleaned;
    cleaned.reserve(name.size());
    for (const char c : name) {
        const auto u = static_cast<unsigned char>(c);
        const bool refused = u < 0x20 || c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|';
        cleaned.push_back(refused ? '_' : c);
    }
    while (!cleaned.empty() && (cleaned.back() == '.' || cleaned.back() == ' ')) {
        cleaned.pop_back();
    }
    while (!cleaned.empty() && cleaned.front() == ' ') {
        cleaned.erase(cleaned.begin());
    }
    if (cleaned.empty() || reservedDeviceName(cleaned)) {
        return std::wstring(fallback);
    }
    return widen(cleaned);
}

int compareVersions(std::string_view a, std::string_view b) noexcept {
    const auto next = [](std::string_view& text) {
        const std::size_t dot = text.find('.');
        const std::string_view part = text.substr(0, dot);
        text = dot == std::string_view::npos ? std::string_view() : text.substr(dot + 1);
        return part;
    };
    const auto numeric = [](std::string_view part) {
        return !part.empty() && std::all_of(part.begin(), part.end(), [](char c) { return c >= '0' && c <= '9'; });
    };
    while (!a.empty() || !b.empty()) {
        std::string_view left = next(a);
        std::string_view right = next(b);
        if (left.empty()) {
            left = "0";
        }
        if (right.empty()) {
            right = "0";
        }
        if (numeric(left) && numeric(right)) {
            while (left.size() > 1 && left.front() == '0') {
                left.remove_prefix(1);
            }
            while (right.size() > 1 && right.front() == '0') {
                right.remove_prefix(1);
            }
            if (left.size() != right.size()) {
                return left.size() < right.size() ? -1 : 1;
            }
        } else if (numeric(left) != numeric(right)) {
            return numeric(left) ? -1 : 1; // a number orders before text
        }
        const int order = left.compare(right);
        if (order != 0) {
            return order < 0 ? -1 : 1;
        }
    }
    return 0;
}

std::wstring joinPath(std::wstring_view base, std::string_view relative) {
    std::wstring out(base);
    if (!out.empty() && out.back() != L'\\' && out.back() != L'/') {
        out.push_back(L'\\');
    }
    std::wstring tail = widen(relative);
    std::replace(tail.begin(), tail.end(), L'/', L'\\');
    return out + tail;
}

bool samePath(std::wstring_view a, std::wstring_view b) noexcept {
    const auto trimmed = [](std::wstring_view path) {
        while (!path.empty() && (path.back() == L'\\' || path.back() == L'/')) {
            path.remove_suffix(1);
        }
        return path;
    };
    a = trimmed(a);
    b = trimmed(b);
    return a.size() == b.size() &&
           CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

std::string hexOf(const Digest& digest) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (const std::uint8_t byte : digest) {
        out.push_back(kDigits[byte >> 4]);
        out.push_back(kDigits[byte & 0x0f]);
    }
    return out;
}

bool parseHex(std::string_view text, Digest& digest) noexcept {
    if (text.size() != 64) {
        return false;
    }
    const auto value = [](char c) -> int {
        if (c >= '0' && c <= '9') {
            return c - '0';
        }
        if (c >= 'a' && c <= 'f') {
            return c - 'a' + 10;
        }
        if (c >= 'A' && c <= 'F') {
            return c - 'A' + 10;
        }
        return -1;
    };
    for (std::size_t i = 0; i < 32; ++i) {
        const int high = value(text[2 * i]);
        const int low = value(text[2 * i + 1]);
        if (high < 0 || low < 0) {
            return false;
        }
        digest[i] = static_cast<std::uint8_t>((high << 4) | low);
    }
    return true;
}

} // namespace keel::installer
