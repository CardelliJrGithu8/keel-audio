#include <keel/base/path.hpp>

#include <climits>
#include <string>

#include <windows.h>

namespace keel::base {

namespace {

/// `text` in UTF-16 through `codePage`, or empty when `flags` refuses it. A length past what the API
/// takes (INT_MAX bytes) is refused as well; no path is that long.
std::wstring widen(std::string_view text, UINT codePage, DWORD flags) {
    if (text.empty() || text.size() > static_cast<std::size_t>(INT_MAX)) {
        return {};
    }
    const int bytes = static_cast<int>(text.size());
    const int length = MultiByteToWideChar(codePage, flags, text.data(), bytes, nullptr, 0);
    if (length <= 0) {
        return {};
    }
    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(codePage, flags, text.data(), bytes, wide.data(), length);
    return wide;
}

} // namespace

std::filesystem::path pathFromUtf8(std::string_view text) {
    if (text.empty()) {
        return {};
    }
    // MB_ERR_INVALID_CHARS makes the UTF-8 reading all or nothing, so text in the code page, whose bytes
    // above 0x7F rarely form valid UTF-8, falls through to the reading the C runtime would have made.
    std::wstring wide = widen(text, CP_UTF8, MB_ERR_INVALID_CHARS);
    if (wide.empty()) {
        wide = widen(text, CP_ACP, 0);
    }
    return std::filesystem::path(std::move(wide));
}

std::string utf8FromPath(const std::filesystem::path& path) {
    const std::wstring& wide = path.native();
    if (wide.empty() || wide.size() > static_cast<std::size_t>(INT_MAX)) {
        return {};
    }
    // Without WC_ERR_INVALID_CHARS an unpaired surrogate becomes U+FFFD rather than a failure.
    const int units = static_cast<int>(wide.size());
    const int length = WideCharToMultiByte(CP_UTF8, 0, wide.data(), units, nullptr, 0, nullptr, nullptr);
    if (length <= 0) {
        return {};
    }
    std::string text(static_cast<std::size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), units, text.data(), length, nullptr, nullptr);
    return text;
}

} // namespace keel::base
