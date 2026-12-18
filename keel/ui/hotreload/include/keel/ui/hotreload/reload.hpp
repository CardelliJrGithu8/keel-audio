#pragma once

#include <keel/base/roles.hpp>
#include <keel/ui/core/scene.hpp>

#include <cstdint>
#include <string>
#include <vector>

// Hot reload for development builds (docs/UI_DESIGN.md §12, R-UI-05): files are polled by
// modification time from the UI thread (a frame or a timer tick), so no watcher thread exists
// and nothing runs inside a host that did not ask for it. Threads: Control (UI thread).

namespace keel::ui {

/// Tracks modification times of files.
class FileWatcher {
public:
    void watch(std::string path);
    void clear() noexcept { entries_.clear(); }
    [[nodiscard]] std::size_t size() const noexcept { return entries_.size(); }
    /// True when any watched file changed, appeared or disappeared since the previous call.
    bool poll();

private:
    struct Entry {
        std::string path;
        std::int64_t stamp = 0; ///< 0 when the file is absent
    };
    static std::int64_t stampOf(const std::string& path) noexcept;
    std::vector<Entry> entries_;
};

/// Reloads a theme file into a scene whenever it changes: the scene's theme becomes `base`
/// merged with the file. Failures keep the previous theme and are reported by lastError().
class ThemeReloader {
public:
    ThemeReloader(const base::NonRealtime& nrt, Scene& scene, std::string path, Theme base = Theme::defaultDark());
    /// Checks the file; returns true when the theme was reloaded.
    bool poll();
    /// Loads now regardless of the timestamp.
    bool reload();
    [[nodiscard]] const std::string& lastError() const noexcept { return error_; }
    [[nodiscard]] std::uint32_t reloadCount() const noexcept { return reloads_; }

private:
    const base::NonRealtime* nrt_;
    Scene* scene_;
    std::string path_;
    Theme base_;
    FileWatcher watcher_;
    std::string error_;
    std::uint32_t reloads_ = 0;
};

} // namespace keel::ui
