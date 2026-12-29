// Hot reload: file stamps, theme reload on change, rejection of bad files.

#include <keel/base/file.hpp>
#include <keel/testing/test.hpp>
#include <keel/ui/hotreload/reload.hpp>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>

using namespace keel;
using namespace keel::ui;

namespace {

std::string scratchPath(const char* name) {
    // One file set per test process: two suites running side by side (a verify leg and the
    // sanitizer leg) must not race on the same names.
    static const std::string suffix = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    return (std::filesystem::temp_directory_path() / (suffix + "-" + name)).string();
}

bool writeText(const base::NonRealtime& nrt, const std::string& path, std::string_view text) {
    base::File file;
    if (!file.open(nrt, path.c_str(), base::File::Mode::Write).ok()) {
        return false;
    }
    auto written = file.write(std::span<const std::byte>(reinterpret_cast<const std::byte*>(text.data()), text.size()));
    return written.ok() && file.flush().ok();
}

void bumpClock() {
    // File times resolve to 100 ns on NTFS; a short sleep keeps consecutive writes distinct.
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
}

} // namespace

KEEL_TEST(ui_hotreload_watcher_detects_changes) {
    base::NonRealtime nrt;
    const std::string path = scratchPath("keel_watch_test.txt");
    std::remove(path.c_str());
    FileWatcher watcher;
    watcher.watch(path); // absent
    KEEL_CHECK(!watcher.poll());
    KEEL_REQUIRE(writeText(nrt, path, "one"));
    KEEL_CHECK(watcher.poll()); // appeared
    KEEL_CHECK(!watcher.poll());
    bumpClock();
    KEEL_REQUIRE(writeText(nrt, path, "two"));
    KEEL_CHECK(watcher.poll()); // modified
    std::remove(path.c_str());
    KEEL_CHECK(watcher.poll()); // disappeared
    KEEL_CHECK(!watcher.poll());
}

KEEL_TEST(ui_hotreload_theme_reloads_and_keeps_previous_on_error) {
    base::NonRealtime nrt;
    const std::string path = scratchPath("keel_theme_test.json");
    KEEL_REQUIRE(writeText(nrt, path, R"({"colors": {"accent": "#112233"}})"));
    Scene scene;
    scene.setSize({10.0f, 10.0f});
    ThemeReloader reloader(nrt, scene, path);
    KEEL_CHECK(!reloader.poll()); // unchanged since construction
    KEEL_CHECK(reloader.reload());
    KEEL_CHECK(scene.theme().color(theme::kColorAccent) == Color::hex(0x112233ffu));
    KEEL_CHECK(scene.theme().has(theme::kColorSurface)); // base tokens kept
    KEEL_CHECK_EQ(reloader.reloadCount(), 1u);
    bumpClock();
    KEEL_REQUIRE(writeText(nrt, path, R"({"colors": {"accent": "#445566"}, "metrics": {"radius": 2}})"));
    KEEL_CHECK(reloader.poll());
    KEEL_CHECK(scene.theme().color(theme::kColorAccent) == Color::hex(0x445566ffu));
    KEEL_CHECK_NEAR(scene.theme().metric(theme::kMetricRadius), 2.0f, 1e-6f);
    bumpClock();
    KEEL_REQUIRE(writeText(nrt, path, "{ this is not json"));
    KEEL_CHECK(!reloader.poll());
    KEEL_CHECK(!reloader.lastError().empty());
    KEEL_CHECK(scene.theme().color(theme::kColorAccent) == Color::hex(0x445566ffu)); // kept
    std::remove(path.c_str());
    KEEL_CHECK(!reloader.poll());
    KEEL_CHECK(!reloader.lastError().empty());
}
