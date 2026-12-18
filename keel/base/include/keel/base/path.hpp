#pragma once

#include <filesystem>
#include <string>
#include <string_view>

// Paths are UTF-8 text in Keel, on every platform: the UI's dialogs and drops hand them over that way
// (keel/ui/core/files.hpp), and a CLAP host's strings are UTF-8. On Windows the narrow C runtime and
// std::filesystem read narrow text in the process's ANSI code page instead, which the host chooses and
// the plug-in cannot, so a name outside ASCII opened the wrong file or none. Worse, built as Keel builds
// (no exceptions), std::filesystem::path::string() ends the process on a name that code page cannot hold
// (0xC0000409, measured 2026-09-24): a preset copied into the user folder under a Japanese name took the
// host down with it. Every file-system boundary goes through these two instead.

namespace keel::base {

/// The file-system path `text` names. Text that is valid UTF-8 is read as UTF-8. Anything else is read
/// in the process's ANSI code page, as the narrow C runtime always read it: a path a command line or an
/// environment variable gave that way still opens what it named. On other platforms the text is the
/// path. Never fails.
[[nodiscard]] std::filesystem::path pathFromUtf8(std::string_view text);

/// A path as UTF-8 text, for display, for storage and for handing back to pathFromUtf8. On Windows a
/// name that is not valid UTF-16 (an unpaired surrogate) comes back with U+FFFD in its place, so the
/// text never ends the process where path::string() would. Never fails.
[[nodiscard]] std::string utf8FromPath(const std::filesystem::path& path);

} // namespace keel::base
