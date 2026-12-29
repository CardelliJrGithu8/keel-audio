#include <keel/app/app.hpp>

#include <keel/app/device_settings.hpp>
#include <keel/app/settings_sheet.hpp>
#include <keel/base/clock.hpp>
#include <keel/base/file.hpp>
#include <keel/base/rt_guard.hpp>
#include <keel/base/thread.hpp>
#include <keel/processor/feeds.hpp>
#include <keel/processor/instance.hpp>
#include <keel/presets/library.hpp>
#if KEEL_HAS_UI
#include <keel/ui/gpu/renderer.hpp>
#include <keel/ui/platform/window.hpp>
#include <keel/ui/text/font.hpp>
#endif

#include <atomic>
#include <cstdio>
#include <cstring>

#if KEEL_OS_WINDOWS
#include <windows.h>
#else
#include <csignal>
#endif

namespace keel::app {

namespace {

std::atomic<bool> gStop{false};
std::atomic<bool> gHandlerInstalled{false};

#if KEEL_OS_WINDOWS
BOOL WINAPI consoleHandler(DWORD type) {
    if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT || type == CTRL_CLOSE_EVENT) {
        gStop.store(true, std::memory_order_release);
        return TRUE;
    }
    return FALSE;
}
#else
void signalHandler(int) { gStop.store(true, std::memory_order_release); }
#endif

const char* modeName(devices::ShareMode mode) noexcept { return mode == devices::ShareMode::Exclusive ? "exclusive" : "shared"; }

void printStreamInfo(const devices::StreamInfo& info) {
    std::printf("stream: %s, %s at %.0f Hz, %u frames (%.1f ms), %u out", info.outputDevice.c_str(), modeName(info.mode), info.sampleRate,
                info.bufferFrames, info.sampleRate > 0.0 ? 1000.0 * info.bufferFrames / info.sampleRate : 0.0, info.outputChannels);
    if (info.inputChannels > 0) {
        std::printf(", %u in from %s", info.inputChannels, info.inputDevice.c_str());
    }
    std::printf(", latency out %u / in %u frames [%s]\n", info.outputLatency, info.inputLatency, info.backend.c_str());
}

void printSummary(const RunSummary& summary) {
    const devices::StreamStats& s = summary.streamStats;
    const formats::standalone::HostStats& h = summary.hostStats;
    std::printf("summary: %llu callbacks, %llu frames, %llu overruns, worst %.3f ms, last %.3f ms, realtime priority %s\n",
                static_cast<unsigned long long>(s.callbacks), static_cast<unsigned long long>(s.framesProcessed),
                static_cast<unsigned long long>(s.overruns), static_cast<double>(s.worstNanos) * 1.0e-6, static_cast<double>(s.lastNanos) * 1.0e-6,
                s.realtimePriority ? "yes" : "no");
    // The worst interval between callback starts, printed beside the stream's block length because
    // the raw number means nothing alone: a shared-mode wake that runs a little late is normal. It
    // is a maximum of scheduling plus the previous callback and its device I/O, not a glitch count.
    // The block length is not always the wake interval: WASAPI's converted shared path wakes at the
    // engine's default period whatever the block size (docs/DEVICES.md, the stream contract).
    const devices::StreamInfo& info = summary.stream;
    std::printf("         worst start gap %.3f ms (period %.3f ms)\n", static_cast<double>(s.worstStartGapNanos) * 1.0e-6,
                info.sampleRate > 0.0 ? 1000.0 * info.bufferFrames / info.sampleRate : 0.0);
    if (s.inputDrops > 0 || s.inputDiscontinuities > 0 || h.midiIn > 0 || h.midiInDropped > 0 || h.eventsDropped > 0 ||
        h.midiOut > 0 || h.processErrors > 0) {
        std::printf("         input frames dropped %llu, capture discontinuities %llu, MIDI in %llu (dropped %llu), events dropped %llu, "
                    "MIDI out %llu (dropped %llu), process errors %llu\n",
                    static_cast<unsigned long long>(s.inputDrops), static_cast<unsigned long long>(s.inputDiscontinuities),
                    static_cast<unsigned long long>(h.midiIn),
                    static_cast<unsigned long long>(h.midiInDropped), static_cast<unsigned long long>(h.eventsDropped),
                    static_cast<unsigned long long>(h.midiOut), static_cast<unsigned long long>(h.midiOutDropped),
                    static_cast<unsigned long long>(h.processErrors));
    }
}

struct Loop {
    formats::standalone::Host* host;
    bool (*shouldStop)();
    std::uint64_t deadlineNanos;
    bool profile = false;          ///< --profile: the window title carries the block-time report
    std::uint64_t nextTitle = 0;   ///< when the title is next refreshed

    [[nodiscard]] bool done() const noexcept {
        if (stopRequested() || (shouldStop != nullptr && shouldStop())) {
            return true;
        }
        return deadlineNanos != 0 && base::monotonicNanos() >= deadlineNanos;
    }

    formats::standalone::IdleReport tick() {
        formats::standalone::IdleReport report = host->idle();
        if (report.streamFailed) {
            std::printf("stream: the device went away; reopen %s\n", report.reopenStatus.ok() ? "succeeded" : report.reopenStatus.error().message);
        } else if (report.restartRequested) {
            std::printf("stream: restarted at the product's request (%s)\n", report.reopenStatus.ok() ? "ok" : report.reopenStatus.error().message);
        }
        return report;
    }
};

#if KEEL_HAS_UI
/// The commands the window's menu carries (ui::platform::Window::addMenuCommand).
constexpr std::uint32_t kMenuSettings = 0;
constexpr std::uint32_t kMenuInput = 1;

class WindowDriver final : public ui::platform::WindowListener {
public:
    WindowDriver(Loop& loop, ui::Editor& editor, const ui::EditorSizing& sizing, DeviceSettings& settings, SettingsSheet& sheet,
                 std::string product)
        : loop_(&loop), editor_(&editor), sizing_(sizing), settings_(&settings), sheet_(&sheet), product_(std::move(product)) {}

    void onMenuCommand(ui::platform::Window& window, std::uint32_t command) override {
        if (command == kMenuSettings) {
            sheet_->open();
        } else if (command == kMenuInput) {
            static_cast<void>(settings_->setInputEnabled(!settings_->inputEnabled()));
            sheet_->sync();
            showInputState(window);
        }
    }
    /// Ctrl+, reaches the sheet whatever has the focus in the product's editor.
    bool onKey(ui::platform::Window& window, const ui::KeyEvent& event) override {
        static_cast<void>(window);
        if (!isSettingsShortcut(event)) {
            return false;
        }
        if (!event.repeat) {
            sheet_->toggle();
        }
        return true;
    }
    /// The title and the menu's check mark follow the input switch, whoever moved it.
    void showInputState(ui::platform::Window& window) {
        const bool on = settings_->inputEnabled();
        if (inputShown_ && on == inputShownOn_) {
            return;
        }
        inputShown_ = true;
        inputShownOn_ = on;
        window.setMenuCommandChecked(kMenuInput, on);
        if (!loop_->profile) {
            window.setTitle(windowTitle(product_, settings_->takesAudioInput() && !on).c_str());
        }
    }
    /// The size the person dragged the window to goes into the instance, so that a saved session
    /// opens the window at it again.
    void onResized(ui::platform::Window& window, ui::Size size) override {
        if (!sizing_.resizable()) {
            return;
        }
        if (sizing_.resizing() == ui::Resizing::Zoom) {
            loop_->host->instance().setEditorState({sizing_.preferred().width, sizing_.preferred().height, window.zoom()});
        } else {
            loop_->host->instance().setEditorState({size.width, size.height, 1.0f});
        }
    }
    void onTick(ui::platform::Window& window) override {
        const formats::standalone::IdleReport report = loop_->tick();
        if (sheet_->isOpen() && (report.devicesChanged || report.streamFailed || report.restartRequested)) {
            if (report.devicesChanged) {
                settings_->refresh(); // a device came or went while the sheet shows the lists
            }
            sheet_->sync();
        }
        editor_->poll();
        showInputState(window);
        if (loop_->profile && base::monotonicNanos() >= loop_->nextTitle) {
            // The profiler overlay: the block-time feed in the window title, twice a second.
            const processor::DeadlineSample& d = loop_->host->instance().feeds().deadlines.latest();
            const std::string name = windowTitle(product_, settings_->takesAudioInput() && !settings_->inputEnabled());
            char title[320];
            std::snprintf(title, sizeof(title), "%s - %.2f ms last, %.2f ms mean, %.2f ms worst, %.0f %% of budget, %llu overruns",
                          name.c_str(), d.lastNs * 1.0e-6, d.meanNs * 1.0e-6, d.worstNs * 1.0e-6, d.budgetPercent,
                          static_cast<unsigned long long>(d.overruns));
            window.setTitle(title);
            loop_->nextTitle = base::monotonicNanos() + 500'000'000ull;
        }
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        if (loop_->host->takeResizeRequest(width, height) && width > 0 && height > 0) {
            window.setSize(ui::Size{static_cast<float>(width), static_cast<float>(height)});
        }
        if (loop_->done()) {
            window.close();
        }
    }

private:
    Loop* loop_;
    ui::Editor* editor_;
    ui::EditorSizing sizing_;
    DeviceSettings* settings_;
    SettingsSheet* sheet_;
    std::string product_;
    bool inputShown_ = false;   ///< the title and the check mark have been set once
    bool inputShownOn_ = false; ///< what they show
};

/// Runs the editor in a window; false when no window could be made (headless session). `running`
/// is the configuration the settings sheet changes, kept in `settingsPath`.
bool runWindow(const base::NonRealtime& nrt, const Product& product, formats::standalone::Host& host, Loop& loop, Config& running,
               const std::string& settingsPath, const base::Status& startRefusal) {
    auto fonts = ui::text::FontLibrary::create(nrt);
    if (!fonts.ok()) {
        std::fprintf(stderr, "window: fonts unavailable (%s)\n", fonts.error().message);
        return false;
    }
    auto renderer = ui::gpu::Renderer::create(nrt, {});
    if (!renderer.ok()) {
        std::fprintf(stderr, "window: no renderer (%s)\n", renderer.error().message);
        return false;
    }
    renderer.value()->setGlyphRasterizer(&fonts.value()->rasterizer());
    std::unique_ptr<ui::Editor> editor = product.createEditor(nrt, host.instance(), *fonts.value());
    if (editor == nullptr) {
        return false;
    }
    // What the person's system asks, then the appearance they chose, before the size: another
    // appearance can want another size (docs/VISUAL_SYSTEM.md §11, §15).
    editor->scene().setSystemPreferences(ui::platform::systemPreferences());
    editor->rememberAppearance(nrt);
    // The settings go on the editor's scene after the editor built it, so they lie above it.
    const std::string name = product.spec != nullptr ? product.spec->name : "Keel";
    DeviceSettings settings(nrt, host, running, settingsPath);
    settings.noteStartRefusal(startRefusal); // the sheet says what the kept choices were refused with
    SettingsSheet sheet(editor->scene(), settings, name);
    const std::string title = windowTitle(name, host.modelTakesAudioInput() && !host.inputEnabled());
    // The window opens at the size the session left the editor at, held to the editor's policy, and
    // the person drags it within that policy (docs/adr/0047-resizable-editors.md).
    const ui::EditorSizing sizing(editor->sizePolicy(), editor->preferredSize());
    const processor::Instance::EditorState stored = host.instance().editorState();
    const ui::EditorGeometry geometry = sizing.restore({{stored.width, stored.height}, stored.zoom});
    ui::platform::WindowOptions options;
    options.title = title.c_str();
    options.size = ui::EditorSizing::client(geometry);
    options.resizable = sizing.resizable();
    options.minimumSize = sizing.minimumClient();
    options.maximumSize = sizing.resizable() ? sizing.maximumClient() : ui::Size{};
    if (sizing.keepsAspectRatio()) {
        options.aspectRatio = sizing.preferred().width / sizing.preferred().height;
    }
    if (sizing.resizing() == ui::Resizing::Zoom) {
        options.contentSize = sizing.preferred();
    }
    options.tickIntervalMs = 33;
    auto window = ui::platform::Window::create(nrt, options, editor->scene(), *renderer.value());
    if (!window.ok()) {
        std::fprintf(stderr, "window: could not create a window (%s)\n", window.error().message);
        return false;
    }
    ui::platform::Window& shown = *window.value();
    static_cast<void>(shown.addMenuCommand(kMenuSettings, "Audio and MIDI settings\xE2\x80\xA6\tCtrl+,"));
    if (host.modelTakesAudioInput()) {
        static_cast<void>(shown.addMenuCommand(kMenuInput, "Feed the audio input"));
    }
    WindowDriver driver(loop, *editor, sizing, settings, sheet, name);
    shown.setListener(&driver);
    driver.showInputState(shown);
    std::printf("window: %s, %.0f x %.0f at %.2fx\n", renderer.value()->adapterName(), static_cast<double>(options.size.width),
                static_cast<double>(options.size.height), static_cast<double>(window.value()->scale()));
    ui::platform::runUntilClosed(*window.value());
    return true;
}
#endif

} // namespace

void installStopHandler() noexcept {
    if (gHandlerInstalled.exchange(true)) {
        return;
    }
#if KEEL_OS_WINDOWS
    SetConsoleCtrlHandler(&consoleHandler, TRUE);
#else
    std::signal(SIGINT, &signalHandler);
    std::signal(SIGTERM, &signalHandler);
#endif
}

bool stopRequested() noexcept { return gStop.load(std::memory_order_acquire); }
void requestStop() noexcept { gStop.store(true, std::memory_order_release); }

void listDevices(const base::NonRealtime& nrt, devices::DeviceManager& manager, std::FILE* out) {
    if (out == nullptr) {
        out = stdout;
    }
    for (devices::Direction direction : {devices::Direction::Output, devices::Direction::Input}) {
        std::fprintf(out, "%s devices:\n", direction == devices::Direction::Output ? "Audio output" : "Audio input");
        auto list = manager.audioDevices(nrt, direction);
        if (!list.ok() || list.value().empty()) {
            std::fprintf(out, "  (none)\n");
            continue;
        }
        for (const devices::DeviceInfo& d : list.value()) {
            std::fprintf(out, "  %s%s\n      id %s\n      %u channels, %.0f Hz, period %u frames (minimum %u)%s\n", d.name.c_str(),
                         d.isDefault ? " [default]" : "", d.id.c_str(), d.channels, d.defaultSampleRate, d.defaultBufferFrames,
                         d.minimumBufferFrames, d.supportsExclusive ? ", exclusive mode available" : "");
        }
    }
    for (devices::Direction direction : {devices::Direction::Input, devices::Direction::Output}) {
        std::fprintf(out, "%s:\n", direction == devices::Direction::Input ? "MIDI inputs" : "MIDI outputs");
        auto list = manager.midiDevices(nrt, direction);
        if (!list.ok() || list.value().empty()) {
            std::fprintf(out, "  (none)\n");
            continue;
        }
        for (const devices::MidiDeviceInfo& d : list.value()) {
            std::fprintf(out, "  %s%s\n      id %s\n", d.name.c_str(), d.isDefault ? " [default]" : "", d.id.c_str());
        }
    }
}

int runWithOptions(const base::NonRealtime& nrt, const Product& product, const Options& options, bool (*shouldStop)(), RunSummary* summary) {
    // A standalone application does not abort itself either: the summary reports what happened
    // (docs/REALTIME_SAFETY.md RS-8).
    base::guard::setHandler(&base::guard::recordAndContinue);
    RunSummary local;
    RunSummary& out = summary != nullptr ? *summary : local;
    if (options.help) {
        std::fputs(usage(), stdout);
        return 0;
    }
    if (product.create == nullptr) {
        std::fprintf(stderr, "app: the product has no instance factory\n");
        return out.exitCode = 2;
    }
#if KEEL_HAS_UI
    // Before the audio backend, which would otherwise commit this thread to an apartment of its
    // own and leave the editor without file dialogs or dropped files (docs/UI_DESIGN.md §10).
    if (!options.headless && product.createEditor != nullptr) {
        ui::platform::prepareThread();
    }
#endif
    formats::standalone::HostOptions hostOptions;
    hostOptions.tempo = options.config.tempo > 0.0 ? options.config.tempo : 120.0;
    hostOptions.workers = options.config.workers;
    formats::standalone::Host host(nrt, hostOptions);
    if (options.listDevices) {
        listDevices(nrt, host.devices(), stdout);
        return 0;
    }
    const base::Status created = host.createInstance(product.create);
    if (!created.ok()) {
        std::fprintf(stderr, "app: could not create the product (%s)\n", created.error().message);
        return out.exitCode = 2;
    }

    // Session and parameters before the stream opens, so the first block is right.
    // A session file this build refuses - a newer build's, a damaged one, one a sync client holds - is never
    // written over at exit: the run saves beside it instead (the review of 2026-11-12, host F2).
    std::string sessionOut = options.config.session;
    if (!options.config.session.empty() && base::fileExists(nrt, options.config.session.c_str())) {
        const base::Status loaded = host.loadSession(options.config.session.c_str());
        if (loaded.ok()) {
            std::printf("session: loaded %s\n", options.config.session.c_str());
        } else {
            sessionOut = options.config.session + ".recovered.json";
            std::fprintf(stderr, "session: could not load %s (%s); starting from defaults, and this run's session goes to %s\n",
                         options.config.session.c_str(), loaded.error().message, sessionOut.c_str());
        }
    }
    if (!options.preset.empty()) {
        // A file, or the name of one of the product's factory presets.
        const presets::FactoryPreset* factory = product.factoryPresets != nullptr && !base::fileExists(nrt, options.preset.c_str())
                                                    ? presets::findFactoryPreset(product.factoryPresets(), options.preset)
                                                    : nullptr;
        const base::Status loaded = factory != nullptr ? presets::loadBytes(host.instance(), factory->bytes)
                                                       : presets::loadFile(nrt, host.instance(), options.preset.c_str());
        if (loaded.ok()) {
            std::printf("preset: loaded %s\n", options.preset.c_str());
        } else {
            std::fprintf(stderr, "preset: could not load %s (%s)\n", options.preset.c_str(), loaded.error().message);
            return out.exitCode = 2;
        }
    }
    for (const ParameterSetting& setting : options.parameters) {
        if (!host.setParameterText(setting.id, setting.value.c_str())) {
            std::fprintf(stderr, "app: unknown parameter or value: %s=%s\n", setting.id.c_str(), setting.value.c_str());
            return out.exitCode = 2;
        }
    }

    // The configuration this run keeps: the settings sheet changes it, and saves it.
    Config running = options.config;
    bool wantsWindow = false;
#if KEEL_HAS_UI
    wantsWindow = !options.headless && product.createEditor != nullptr;
#endif
    // Spectral Scrambler's ask (KEEL_AUDIT.md §2.5): in a window, an effect's input starts off.
    const bool takesInput = host.modelTakesAudioInput();
    const bool inputOn = inputStartsEnabled(running, wantsWindow, takesInput);
    host.setInputEnabled(inputOn);

    // What the command line named must open as named. What a file kept must not keep the window from
    // opening: openStartStream says how it gives way. Switched on in a window with no input named,
    // the platform's default input is opened.
    const Config kept = running;
    const StartStream start = openStartStream(nrt, host, running, options.devicesAsked || !wantsWindow, wantsWindow && takesInput && inputOn);
    if (!start.opened.ok()) {
        if (start.deviceMissing) {
            std::fprintf(stderr, "app: audio device (output '%s', input '%s'): %s\n", running.outputDevice.c_str(), running.inputDevice.c_str(),
                         start.opened.error().message);
            return out.exitCode = 2;
        }
        std::fprintf(stderr, "app: could not open the audio stream (%s)\n", start.opened.error().message);
        return out.exitCode = 3;
    }
    if (!start.refused.ok()) {
        std::fprintf(stderr, "app: the kept audio settings would not open (output '%s', input '%s': %s); running on what did\n",
                     kept.outputDevice.c_str(), kept.inputDevice.c_str(), start.refused.error().message);
    }
    out.streamOpened = true;
    out.stream = *host.streamInfo();
    printStreamInfo(out.stream);
    if (takesInput && !inputOn) {
        std::printf("input: off; %s\n", wantsWindow ? "the window's menu or Ctrl+, switches it on" : "--input-on feeds it to the product");
    }
    for (const formats::standalone::Host::InputFeed& feed : host.inputFeeds()) {
        if (!feed.main) {
            std::printf("input: %s\n", describeInputFeed(feed).c_str()); // a sidechain's source, or that it has none
        }
    }
    if (host.workerPool() != nullptr) {
        const rt::WorkerPool& pool = *host.workerPool();
        if (pool.realtimeReady()) {
            std::printf("workers: %u realtime worker thread%s\n", pool.workerCount(), pool.workerCount() == 1 ? "" : "s");
        } else {
            std::printf("workers: %u requested, running serially (%s)\n", pool.workerCount(), pool.readyStatus().error().message);
        }
    } else if (options.config.workers > 0) {
        std::printf("workers: %u requested, the pool could not start\n", options.config.workers);
    }

    if (!running.midiInput.empty()) {
        auto id = resolveMidiDevice(nrt, host.devices(), devices::Direction::Input, running.midiInput);
        const base::Status status = id.ok() ? host.openMidiInput(id.value()) : id.status();
        if (status.ok()) {
            std::printf("midi in: %s\n", host.midiInput()->device().name.c_str());
        } else {
            std::fprintf(stderr, "midi in: '%s' not opened (%s)\n", running.midiInput.c_str(), status.error().message);
        }
    }
    if (!running.midiOutput.empty()) {
        auto id = resolveMidiDevice(nrt, host.devices(), devices::Direction::Output, running.midiOutput);
        const base::Status status = id.ok() ? host.openMidiOutput(id.value()) : id.status();
        if (status.ok()) {
            std::printf("midi out: %s\n", host.midiOutput()->device().name.c_str());
        } else {
            std::fprintf(stderr, "midi out: '%s' not opened (%s)\n", running.midiOutput.c_str(), status.error().message);
        }
    }

    installStopHandler();
    Loop loop{&host, shouldStop, options.seconds > 0.0 ? base::monotonicNanos() + static_cast<std::uint64_t>(options.seconds * 1.0e9) : 0};
    loop.profile = options.profile;
    bool windowed = false;
#if KEEL_HAS_UI
    if (wantsWindow) {
        windowed = runWindow(nrt, product, host, loop, running, options.settingsPath, start.refused);
    }
#endif
    if (!windowed) {
        if (options.seconds > 0.0) {
            std::printf("running headless for %.1f s (Ctrl+C stops)\n", options.seconds);
        } else {
            std::printf("running headless (Ctrl+C stops)\n");
        }
        std::uint64_t nextReport = base::monotonicNanos() + 1'000'000'000ull;
        while (!loop.done()) {
            loop.tick();
            base::sleepMillis(nrt, 10);
            if (options.profile && base::monotonicNanos() >= nextReport) {
                // The block-time feed the host publishes per block (docs/TOOLING.md, keel profile).
                const processor::DeadlineSample& d = host.instance().feeds().deadlines.latest();
                std::printf("profile: %llu blocks, last %.3f ms, mean %.3f ms, worst %.3f ms, %.1f %% of budget, %llu overruns\n",
                            static_cast<unsigned long long>(d.blocks), d.lastNs * 1.0e-6, d.meanNs * 1.0e-6, d.worstNs * 1.0e-6,
                            d.budgetPercent, static_cast<unsigned long long>(d.overruns));
                std::fflush(stdout);
                nextReport += 1'000'000'000ull;
            }
        }
    }
    out.windowShown = windowed;

    host.closeStream(); // first: with no callback running the two counters agree
    host.closeMidi();
    out.streamStats = host.streamStats();
    out.hostStats = host.stats();
    printSummary(out);
    if (!sessionOut.empty()) {
        const base::Status saved = host.saveSession(sessionOut.c_str());
        if (saved.ok()) {
            std::printf("session: saved %s\n", sessionOut.c_str());
        } else {
            std::fprintf(stderr, "session: could not save %s (%s)\n", sessionOut.c_str(), saved.error().message);
        }
    }
    if (!options.configPath.empty() && !base::fileExists(nrt, options.configPath.c_str())) {
        if (options.config.save(nrt, options.configPath.c_str()).ok()) {
            std::printf("config: wrote %s\n", options.configPath.c_str());
        }
    }
    return out.exitCode = 0;
}

int run(const Product& product, int argc, const char* const* argv) {
    base::NonRealtime nrt;
    // What the settings sheet kept for this product, read when no --config names another file.
    const std::string settings = product.spec != nullptr ? settingsFileFor(*product.spec) : std::string();
    base::Result<Options> options = parseCommandLine(nrt, argc, argv, settings.empty() ? nullptr : settings.c_str());
    if (!options.ok()) {
        std::fprintf(stderr, "%s: %s\n\n%s", argc > 0 ? argv[0] : "app", options.error().message, usage());
        return 1;
    }
    return runWithOptions(nrt, product, options.value());
}

} // namespace keel::app
