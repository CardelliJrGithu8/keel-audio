#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

// What the installer's pieces share (docs/INSTALLER.md): an outcome that carries a message a person
// can act on, UTF-8 and UTF-16 conversion, the rules a payload path and a folder name must follow, and
// the order of versions. The installer speaks UTF-16 to Windows everywhere, so product names and user
// profiles outside ASCII work. Windows only.

namespace keel::installer {

using Digest = std::array<std::uint8_t, 32>;

/// The result of one installer step: success, or what went wrong in words a person can act on, with
/// the Windows error behind it when there is one.
struct Outcome {
    bool ok = true;
    std::wstring message;
    unsigned long code = 0; ///< a Windows error code, 0 when the failure has none

    [[nodiscard]] static Outcome success() { return {}; }
    [[nodiscard]] static Outcome failure(std::wstring text, unsigned long systemCode = 0) {
        Outcome outcome;
        outcome.ok = false;
        outcome.message = std::move(text);
        outcome.code = systemCode;
        return outcome;
    }
};

[[nodiscard]] std::wstring widen(std::string_view utf8);
[[nodiscard]] std::string narrow(std::wstring_view utf16);
/// The system's text for a Windows error code, without its trailing line break.
[[nodiscard]] std::wstring systemMessage(unsigned long code);
/// "what: the system's text", the shape every failure that has a Windows error takes.
[[nodiscard]] Outcome systemFailure(std::wstring_view what, unsigned long code);

/// Whether `path` may name a file inside a payload: relative, '/'-separated, no empty, "." or ".."
/// segment, no drive, colon, backslash, wildcard or control character, no Windows device name, and
/// no segment that ends in a dot or a space. Everything the installer writes goes through this.
[[nodiscard]] bool isSafeRelativePath(std::string_view path) noexcept;
/// A product or vendor name made usable as one folder name: characters Windows refuses in a name
/// become '_', trailing dots and spaces go, and an empty result becomes `fallback`.
[[nodiscard]] std::wstring folderName(std::string_view name, std::wstring_view fallback);
/// Orders dotted versions ("1.10.0" after "1.9.2"): parts compare as numbers when both are, as text
/// otherwise, and a missing part counts as "0". Negative, zero or positive, like strcmp.
[[nodiscard]] int compareVersions(std::string_view a, std::string_view b) noexcept;
/// `relative` ('/'-separated) under `base`, with Windows separators.
[[nodiscard]] std::wstring joinPath(std::wstring_view base, std::string_view relative);
/// Whether two Windows paths name the same place, ignoring case and a trailing separator.
[[nodiscard]] bool samePath(std::wstring_view a, std::wstring_view b) noexcept;
[[nodiscard]] std::string hexOf(const Digest& digest);
[[nodiscard]] bool parseHex(std::string_view text, Digest& digest) noexcept;

} // namespace keel::installer
