#include <keel/ui/hotreload/reload.hpp>

#include <keel/base/file.hpp>
#include <keel/base/path.hpp>

#include <chrono>
#include <filesystem>
#include <system_error>
#include <vector>

namespace keel::ui {

// ---- FileWatcher ---------------------------------------------------------------------------------

std::int64_t FileWatcher::stampOf(const std::string& path) noexcept {
    std::error_code ec;
    const auto time = std::filesystem::last_write_time(base::pathFromUtf8(path), ec); // UTF-8, keel/base/path.hpp
    if (ec) {
        return 0;
    }
    const auto ticks = time.time_since_epoch().count();
    return ticks == 0 ? 1 : static_cast<std::int64_t>(ticks);
}

void FileWatcher::watch(std::string path) {
    Entry e;
    e.stamp = stampOf(path);
    e.path = std::move(path);
    entries_.push_back(std::move(e));
}

bool FileWatcher::poll() {
    bool changed = false;
    for (Entry& e : entries_) {
        const std::int64_t stamp = stampOf(e.path);
        if (stamp != e.stamp) {
            e.stamp = stamp;
            changed = true;
        }
    }
    return changed;
}

// ---- ThemeReloader -------------------------------------------------------------------------------

ThemeReloader::ThemeReloader(const base::NonRealtime& nrt, Scene& scene, std::string path, Theme base)
    : nrt_(&nrt), scene_(&scene), path_(std::move(path)), base_(std::move(base)) {
    watcher_.watch(path_);
}

bool ThemeReloader::poll() {
    if (!watcher_.poll()) {
        return false;
    }
    return reload();
}

bool ThemeReloader::reload() {
    base::File file;
    if (!file.open(*nrt_, path_.c_str(), base::File::Mode::Read).ok()) {
        error_ = "cannot open " + path_;
        return false;
    }
    auto size = file.size();
    if (!size.ok() || size.value() > (1u << 20)) {
        error_ = "theme file missing or larger than 1 MB: " + path_;
        return false;
    }
    std::string text(static_cast<std::size_t>(size.value()), '\0');
    std::size_t total = 0;
    while (total < text.size()) {
        auto read = file.read(std::span<std::byte>(reinterpret_cast<std::byte*>(text.data()) + total, text.size() - total));
        if (!read.ok() || read.value() == 0) {
            break;
        }
        total += read.value();
    }
    text.resize(total);
    Theme theme = base_;
    const base::Status merged = theme.mergeJson(text);
    if (!merged.ok()) {
        error_ = std::string("theme file rejected: ") + merged.error().message;
        return false;
    }
    error_.clear();
    scene_->setTheme(theme);
    ++reloads_;
    return true;
}

} // namespace keel::ui
