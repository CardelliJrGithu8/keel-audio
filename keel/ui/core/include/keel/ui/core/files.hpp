#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// Asking the platform for files (docs/UI_DESIGN.md §10): what a scene passes to its host when a
// product needs a path from the user, and what comes back, and the outcome of a drag of files out
// of the window. The scene never opens a dialog or starts a drag itself;
// a host that has none (a test, a headless scene) refuses the request and the product falls back
// to whatever it offers instead. Paths are UTF-8 in the platform's own spelling: on Windows they
// carry drive letters and backslashes, and Keel neither rewrites nor validates them. Threads:
// Control (UI thread).

namespace keel::ui {

/// One entry of a dialog's type list: what to call the group and the extensions it matches,
/// spelled without a dot ("wav", "keelpreset"). An empty extension list matches every file.
struct FileFilter {
    std::string name;
    std::vector<std::string> extensions;
};

enum class FileDialogKind : std::uint8_t {
    OpenFile,     ///< one file that exists
    OpenFiles,    ///< any number of files that exist
    SaveFile,     ///< a new or existing file; the platform asks before overwriting one
    ChooseFolder, ///< one directory that exists
};

struct FileDialogRequest {
    FileDialogKind kind = FileDialogKind::OpenFile;
    std::string title;          ///< the dialog's caption; empty for the platform's wording
    std::string startDirectory; ///< where it opens; empty for wherever the platform last was
    std::string suggestedName;  ///< SaveFile: what the name field starts with
    std::vector<FileFilter> filters;
    std::size_t selectedFilter = 0; ///< index into `filters` the dialog starts on
    /// SaveFile: appended when the user types a name without one, spelled without a dot. Empty
    /// takes the selected filter's first extension.
    std::string defaultExtension;
};

/// What the user chose. Cancelling gives no paths, which is not an error.
struct FileDialogResult {
    std::vector<std::string> paths;

    [[nodiscard]] bool cancelled() const noexcept { return paths.empty(); }
    /// The first path, or an empty string when the user cancelled.
    [[nodiscard]] const std::string& path() const noexcept {
        static const std::string none;
        return paths.empty() ? none : paths.front();
    }
};

/// Runs on the UI thread once the user has answered, never inside the call that asked.
using FileDialogCallback = std::function<void(const FileDialogResult&)>;

/// How a drag of files out of the window ended (Scene::dragFiles).
enum class FileDragOutcome : std::uint8_t {
    Dropped,   ///< something took the files; what it does with them is its own business
    Cancelled, ///< Escape, a release over nothing that takes files, or the button was up already
};

/// Runs on the UI thread once the drag has ended, never inside the call that started it.
using FileDragCallback = std::function<void(FileDragOutcome)>;

} // namespace keel::ui
