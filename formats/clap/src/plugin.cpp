#include <keel/formats/clap/plugin.hpp>

#include <keel/audio/view.hpp>
#include <keel/base/assert.hpp>
#include <keel/base/mutex.hpp>
#include <keel/base/rt_guard.hpp>
#include <keel/base/thread.hpp>
#include <keel/events/stream.hpp>
#include <keel/events/transport.hpp>
#include <keel/params/automation_inbox.hpp>
#include <keel/params/mapping.hpp>
#include <keel/params/spec.hpp>
#include <keel/processor/block.hpp>
#include <keel/processor/configure.hpp>
#include <keel/processor/state_context.hpp>
#include <keel/presets/library.hpp>
#include <keel/rt/scope.hpp>
#include <clap/ext/audio-ports-activation.h>
#include <clap/ext/preset-load.h>
#include <clap/ext/remote-controls.h>
#include <clap/ext/timer-support.h>
#include <clap/factory/preset-discovery.h>
#include <atomic>
#include <keel/rt/task_set.hpp>
#if KEEL_HAS_UI
#include <keel/ui/bind/binding.hpp>
#include <keel/ui/gpu/renderer.hpp>
#include <keel/ui/platform/window.hpp>
#include <keel/ui/text/font.hpp>
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <new>
#include <utility>

namespace keel::formats::clap {
namespace {

/// One block's events (events::kBlockEventCapacity), which mod::Runtime sizes its controller queue for.
constexpr std::uint32_t kEventCapacity = events::kBlockEventCapacity;
static_assert(kEventCapacity <= events::kBlockEventCapacity,
              "a block may bring no more events than mod::Runtime's controller queue is sized for: raise events::kBlockEventCapacity");
constexpr std::size_t kStateChunk = 16384;
/// The control tick's period (Model::serviceControl): about thirty times a second, as VST3's.
constexpr std::uint32_t kControlTickMilliseconds = 33;

// ---- the control mutex and the host -----------------------------------------------------------------------
// Nothing here calls the host while it holds Instance::controlMutex(), which is not recursive (KEEL SUPPORT
// 2026-12-07; the VST3 adapter's twin is 3085f04e). A host may pump its message loop inside any main-thread
// call it receives - params.rescan, state.mark_dirty, latency.changed, a state stream's read or write - and
// that fires this plug-in's timer and main-thread callback on the same thread, which take the mutex. Until
// 2026-12-07 those calls were made with the mutex held, and such a host ended the process. Now a rescan, a
// dirty state and an editor size the host is told of are owed (Plugin::tellHost) and told on the main thread
// with the mutex free (Plugin::deliverToHost); latency.changed is told inside activate() after the lock; the
// stream is read and written outside it; and a tail change is told from the next block, since clap.tail's
// changed() is [audio-thread].
//
// Called directly, wherever they are asked, because clap/host.h, ext/params.h and ext/gui.h make them
// [thread-safe] and the host serves them later: request_restart, request_callback, request_flush. Nothing in
// the adapter asks for request_resize under the mutex (the editor's tick and requests run without it).

/// The control mutex if it is free, never waited for: a periodic tick skips its locked work while another
/// thread holds it, and while this thread does further out (the mutex refuses re-entry).
class TryLock {
public:
    explicit TryLock(base::Mutex& mutex) noexcept : mutex_(mutex), held_(mutex.tryLock()) {}
    ~TryLock() {
        if (held_) {
            mutex_.unlock();
        }
    }
    TryLock(const TryLock&) = delete;
    TryLock& operator=(const TryLock&) = delete;
    [[nodiscard]] explicit operator bool() const noexcept { return held_; }

private:
    base::Mutex& mutex_;
    bool held_;
};

/// An owed rescan whose asker named no flag: what it was always told, values and text.
constexpr std::uint32_t kRescanUnspecified = 1u << 30;
/// Marks a rescan owed whatever its flags.
constexpr std::uint32_t kRescanOwed = 1u << 31;
/// Marks an editor size owed; the width is in the high word, below this bit, the height in the low.
constexpr std::uint64_t kResizeOwed = 1ull << 63;

/// The narrowest CLAP rescan that covers processor::ParameterRescan `flags`. Values are values alone:
/// names, modules and value-to-text come from the table, which a load does not touch, and a host told
/// they changed reads every one of them again. Names and units are CLAP's INFO and TEXT. Ranges, flags,
/// defaults and the table itself are CLAP_PARAM_RESCAN_ALL, which clap.params allows only while the
/// plug-in is deactivated (deliverToHost asks for the restart first). No flag, or none this knows,
/// is what was always asked: values and text.
[[nodiscard]] clap_param_rescan_flags rescanFlagsOf(std::uint32_t flags) noexcept {
    if ((flags & (processor::RescanInfo | processor::RescanAll)) != 0) {
        return CLAP_PARAM_RESCAN_ALL;
    }
    clap_param_rescan_flags out = 0;
    if ((flags & processor::RescanValues) != 0) {
        out |= CLAP_PARAM_RESCAN_VALUES;
    }
    if ((flags & processor::RescanText) != 0) {
        out |= CLAP_PARAM_RESCAN_TEXT | CLAP_PARAM_RESCAN_INFO;
    }
    if ((flags & kRescanUnspecified) != 0 || out == 0) {
        out |= CLAP_PARAM_RESCAN_VALUES | CLAP_PARAM_RESCAN_TEXT;
    }
    return out;
}

void copyText(char* dst, std::size_t capacity, const char* src) noexcept {
    if (capacity == 0) {
        return;
    }
    std::size_t n = 0;
    while (src != nullptr && src[n] != '\0' && n + 1 < capacity) {
        dst[n] = src[n];
        ++n;
    }
    dst[n] = '\0';
}

[[nodiscard]] const char* portTypeFor(const audio::ChannelLayout& layout) noexcept {
    if (layout == audio::ChannelLayout::mono()) {
        return CLAP_PORT_MONO;
    }
    if (layout == audio::ChannelLayout::stereo()) {
        return CLAP_PORT_STEREO;
    }
    return nullptr;
}

[[nodiscard]] std::uint32_t dialectsToClap(std::uint8_t dialects) noexcept {
    std::uint32_t out = 0;
    if ((dialects & processor::DialectEvents) != 0) {
        out |= CLAP_NOTE_DIALECT_CLAP;
    }
    if ((dialects & processor::DialectMidi1) != 0) {
        out |= CLAP_NOTE_DIALECT_MIDI;
    }
    if ((dialects & processor::DialectUmp) != 0) {
        out |= CLAP_NOTE_DIALECT_MIDI2;
    }
    if ((dialects & processor::DialectMpe) != 0) {
        out |= CLAP_NOTE_DIALECT_MIDI_MPE;
    }
    return out;
}

[[nodiscard]] events::NoteId noteIdOf(std::int32_t noteId, std::int16_t port, std::int16_t channel, std::int16_t key) noexcept {
    events::NoteId id;
    id.id = noteId;
    id.port = port;
    id.channel = channel;
    id.key = key;
    return id;
}

[[nodiscard]] events::ExpressionKind expressionKindOf(clap_note_expression id) noexcept {
    switch (id) {
    case CLAP_NOTE_EXPRESSION_VOLUME: return events::ExpressionKind::Volume;
    case CLAP_NOTE_EXPRESSION_PAN: return events::ExpressionKind::Pan;
    case CLAP_NOTE_EXPRESSION_TUNING: return events::ExpressionKind::Tuning;
    case CLAP_NOTE_EXPRESSION_VIBRATO: return events::ExpressionKind::Vibrato;
    case CLAP_NOTE_EXPRESSION_EXPRESSION: return events::ExpressionKind::Expression;
    case CLAP_NOTE_EXPRESSION_BRIGHTNESS: return events::ExpressionKind::Brightness;
    default: return events::ExpressionKind::Pressure;
    }
}

[[nodiscard]] clap_note_expression expressionIdOf(events::ExpressionKind kind) noexcept {
    switch (kind) {
    case events::ExpressionKind::Volume: return CLAP_NOTE_EXPRESSION_VOLUME;
    case events::ExpressionKind::Pan: return CLAP_NOTE_EXPRESSION_PAN;
    case events::ExpressionKind::Tuning: return CLAP_NOTE_EXPRESSION_TUNING;
    case events::ExpressionKind::Vibrato: return CLAP_NOTE_EXPRESSION_VIBRATO;
    case events::ExpressionKind::Expression: return CLAP_NOTE_EXPRESSION_EXPRESSION;
    case events::ExpressionKind::Brightness: return CLAP_NOTE_EXPRESSION_BRIGHTNESS;
    case events::ExpressionKind::Pressure: return CLAP_NOTE_EXPRESSION_PRESSURE;
    }
    return CLAP_NOTE_EXPRESSION_PRESSURE;
}

[[nodiscard]] events::Transport transportOf(const clap_event_transport_t& t, double sampleRate, base::SamplePosition position) noexcept {
    events::Transport out;
    out.hasTempo = (t.flags & CLAP_TRANSPORT_HAS_TEMPO) != 0;
    out.bpm = out.hasTempo ? t.tempo : 120.0;
    out.hasTimeSignature = (t.flags & CLAP_TRANSPORT_HAS_TIME_SIGNATURE) != 0;
    out.timeSignature.numerator = static_cast<std::int16_t>(t.tsig_num);
    out.timeSignature.denominator = static_cast<std::int16_t>(t.tsig_denom);
    const bool beats = (t.flags & CLAP_TRANSPORT_HAS_BEATS_TIMELINE) != 0;
    const bool seconds = (t.flags & CLAP_TRANSPORT_HAS_SECONDS_TIMELINE) != 0;
    out.hasPosition = beats || seconds;
    // CLAP carries the bar start with the beats time line and has no separate flag for it, so both follow
    // `beats` here; VST3 states the two separately (keel/events/transport.hpp).
    out.hasMusicalPosition = beats;
    out.hasBarPosition = beats;
    out.ppqPosition = beats ? static_cast<double>(t.song_pos_beats) / static_cast<double>(CLAP_BEATTIME_FACTOR) : 0.0;
    out.barStartPpq = beats ? static_cast<double>(t.bar_start) / static_cast<double>(CLAP_BEATTIME_FACTOR) : 0.0;
    out.secondsPosition = seconds ? static_cast<double>(t.song_pos_seconds) / static_cast<double>(CLAP_SECTIME_FACTOR) : 0.0;
    out.samplePosition = seconds ? static_cast<base::SamplePosition>(out.secondsPosition * sampleRate + 0.5) : position;
    out.hasLoop = (t.flags & CLAP_TRANSPORT_IS_LOOP_ACTIVE) != 0;
    out.loopStartPpq = static_cast<double>(t.loop_start_beats) / static_cast<double>(CLAP_BEATTIME_FACTOR);
    out.loopEndPpq = static_cast<double>(t.loop_end_beats) / static_cast<double>(CLAP_BEATTIME_FACTOR);
    out.playing = (t.flags & CLAP_TRANSPORT_IS_PLAYING) != 0;
    out.recording = (t.flags & CLAP_TRANSPORT_IS_RECORDING) != 0;
    out.looping = out.hasLoop;
    out.preroll = (t.flags & CLAP_TRANSPORT_IS_WITHIN_PRE_ROLL) != 0;
    return out;
}

[[nodiscard]] clap_process_status statusOf(processor::ProcessStatus status) noexcept {
    switch (status) {
    case processor::ProcessStatus::Continue: return CLAP_PROCESS_CONTINUE;
    case processor::ProcessStatus::Tail: return CLAP_PROCESS_TAIL;
    case processor::ProcessStatus::Sleep: return CLAP_PROCESS_SLEEP;
    case processor::ProcessStatus::Error: return CLAP_PROCESS_ERROR;
    }
    return CLAP_PROCESS_ERROR;
}

[[nodiscard]] processor::StateContext contextOf(uint32_t contextType) noexcept {
    switch (contextType) {
    case CLAP_STATE_CONTEXT_FOR_PRESET: return processor::StateContext::Preset;
    case CLAP_STATE_CONTEXT_FOR_DUPLICATE: return processor::StateContext::Duplicate;
    default: return processor::StateContext::Project;
    }
}

#if KEEL_HAS_UI
class Plugin;

/// Everything behind clap.gui for one plugin instance: the editor with its scene, a renderer,
/// fonts, and the embedded window once the host provides a parent. Polls the instance on a
/// window timer so that host automation and meters reach the widgets, and keeps the size the
/// editor has (docs/adr/0047-resizable-editors.md).
struct Gui final : public ui::platform::WindowListener {
    Gui(const base::NonRealtime& nrt, processor::Instance& instance, EditorFactory factory, Plugin& plugin) : owner(&plugin) {
        auto f = ui::text::FontLibrary::create(nrt);
        if (!f.ok()) {
            return;
        }
        fonts = std::move(f.value());
        editor = factory(nrt, instance, *fonts);
        if (editor == nullptr) {
            return;
        }
        // What the person's system asks, then the appearance they chose, before the size: another
        // appearance can want another size (docs/VISUAL_SYSTEM.md §11, §15).
        editor->scene().setSystemPreferences(ui::platform::systemPreferences());
        editor->rememberAppearance(nrt);
        auto r = ui::gpu::Renderer::create(nrt, {});
        if (!r.ok()) {
            editor.reset();
            return;
        }
        renderer = std::move(r.value());
        renderer->setGlyphRasterizer(&fonts->rasterizer());
        sizing = ui::EditorSizing(editor->sizePolicy(), editor->preferredSize());
        const processor::Instance::EditorState stored = instance.editorState();
        const ui::EditorGeometry recorded{{stored.width, stored.height}, stored.zoom};
        geometry = sizing.restore(recorded);
        fitting = sizing.resizable() && !ui::EditorSizing::recorded(recorded);
        editor->scene().setSize(geometry.layout);
    }
    ~Gui() override {
        window.reset(); // before the renderer and the scene it draws
        editor.reset();
    }
    [[nodiscard]] bool ok() const noexcept { return editor != nullptr && renderer != nullptr; }
    void onTick(ui::platform::Window&) override;
    void onScaleChanged(ui::platform::Window&, float) override;

    Plugin* owner;
    std::unique_ptr<ui::text::FontLibrary> fonts;
    std::unique_ptr<ui::Editor> editor;
    std::unique_ptr<ui::gpu::Renderer> renderer;
    std::unique_ptr<ui::platform::Window> window;
    ui::EditorSizing sizing;     ///< the product's policy over the tree's preferred size
    ui::EditorGeometry geometry; ///< the size the editor has now
    /// Nothing was recorded when the editor was made, and nobody has chosen a size since: it takes
    /// the room of the monitor it opens on (ui::EditorSizing::opening).
    bool fitting = false;
};
#endif

class Plugin {
public:
    Plugin(const Definition& definition, const clap_host_t* host)
        : definition_(&definition), host_(host), link_(*this), context_(nrt_, rt::RealtimeThreadContext::Config{}),
          eventsIn_(nrt_, kEventCapacity), eventsOut_(nrt_, kEventCapacity) {
        // The product's factory runs here, in the body, when every member of this object exists. A
        // product may tell its host things while it is being made - a fixed latency, a state that is
        // dirty - and the link answers from members declared after `instance_`: until 2026-11-12 the
        // factory ran in the initialiser list, where those members did not exist yet. A latency
        // reported then was written into `latencyPending_` and wiped by that member's own
        // initialiser a moment later, and the other notifications read host pointers that were
        // whatever the allocation held. (Codex found the same order in the VST3 adapter; this is its
        // twin, found when that offer was read.) Nothing reaches the host from here: its extensions
        // are asked for in init(), so the pointers are null, as clap's create_plugin requires.
        instance_ = definition.create(nrt_, link_);
        plugin_.desc = &definition.descriptor;
        plugin_.plugin_data = this;
        plugin_.init = &onInit;
        plugin_.destroy = &onDestroy;
        plugin_.activate = &onActivate;
        plugin_.deactivate = &onDeactivate;
        plugin_.start_processing = &onStartProcessing;
        plugin_.stop_processing = &onStopProcessing;
        plugin_.reset = &onReset;
        plugin_.process = &onProcess;
        plugin_.get_extension = &onGetExtension;
        plugin_.on_main_thread = &onMainThread;
        // Parameter ids are the table's id hashes: stable across versions, independent of order.
        const params::Table& table = instance_->parameters();
        ids_.reserve(table.size());
        for (std::uint32_t i = 0; i < table.size(); ++i) {
            ids_.emplace_back(table.at(i).id.hash, i);
        }
        std::sort(ids_.begin(), ids_.end());
        stateScratch_.reserve(kStateChunk);
    }

    [[nodiscard]] const clap_plugin_t* clapPlugin() const noexcept { return &plugin_; }
    [[nodiscard]] processor::Instance& instance() noexcept { return *instance_; }
    [[nodiscard]] static Plugin& self(const clap_plugin_t* plugin) noexcept { return *static_cast<Plugin*>(plugin->plugin_data); }
    /// Whether `plugin` was created by this adapter (its callbacks are ours).
    [[nodiscard]] static bool owns(const clap_plugin_t* plugin) noexcept {
        return plugin != nullptr && plugin->plugin_data != nullptr && plugin->init == &onInit && plugin->process == &onProcess;
    }

    /// The monitor under the editor changed its scale, or the editor was parented at another scale
    /// than get_size answered with: the host is asked for the size that keeps the layout, or, while
    /// the editor is still fitting its room, for the size that fits the monitor it is on now.
    /// A host that keeps its frame keeps an editor that covers it, and the geometry becomes what that
    /// frame holds at the scale it is now shown at.
    void editorScaleChanged() noexcept {
#if KEEL_HAS_UI
        if (gui_ == nullptr) {
            return;
        }
        const EditorCallback inside(*this);
        if (gui_->window != nullptr) {
            fitEditorRoom(gui_->window->nativeHandle());
        }
        if (!requestEditorPixels(gui_->sizing.pixels(gui_->geometry, editorScale()), false) && gui_ != nullptr && gui_->window != nullptr) {
            const float scale = editorScale();
            gui_->geometry = gui_->sizing.geometry(gui_->sizing.fit(shownEditorPixels(), scale), scale);
        }
#endif
    }

    /// The editor's window ticked. First the frame the host made for it, which a host may have sized
    /// without a word (followEditorFrame); then the editor's poll and the edits it made.
    void editorTicked() noexcept {
#if KEEL_HAS_UI
        if (gui_ == nullptr || gui_->window == nullptr) {
            return;
        }
        const EditorCallback inside(*this);
        followEditorFrame(false);
        if (gui_ == nullptr) {
            return; // the host destroyed the editor while it was asked
        }
        if (gui_->editor != nullptr) {
            gui_->editor->poll();
        }
        askForFlushIfEditsWait(); // the edits a press or a drag made since the last tick
        // What a step the editor took under the control mutex owes the host (an undo's rescan, say).
        deliverToHost();
#endif
    }

    /// The product asked for another editor size, in device-independent pixels (HostLink).
    void editorResizeRequested(std::uint32_t width, std::uint32_t height) noexcept {
#if KEEL_HAS_UI
        if (gui_ == nullptr || !gui_->sizing.resizable()) {
            return;
        }
        const float scale = editorScale();
        const auto toPixels = [scale](std::uint32_t dips) {
            return static_cast<std::uint32_t>(std::max(1L, std::lround(static_cast<double>(dips) * scale)));
        };
        requestEditorPixels(gui_->sizing.fit({toPixels(width), toPixels(height)}, scale), true);
#else
        static_cast<void>(width);
        static_cast<void>(height);
#endif
    }

    /// Main thread: edits from the editor or the model reach a CLAP host only through process() or
    /// params.flush, and a host that is not processing calls neither until the plug-in asks
    /// (clap/ext/params.h, "Turning a knob on the Plugin interface"). So whoever made edits on the
    /// main thread asks here while any wait. A host that is processing serves the request with its
    /// next block. Nothing asked before 2026-10-03: an edit made while a host was not processing
    /// waited for it to start again.
    void askForFlushIfEditsWait() noexcept {
        if (instance_->bridge().pendingEdits() > 0) {
            link_.requestFlush();
        }
    }

private:
    // ---- host link -----------------------------------------------------------------------------------
    struct Link final : processor::HostLink {
        explicit Link(Plugin& owner) noexcept : owner_(&owner) {}
        void requestRestart() noexcept override { owner_->host_->request_restart(owner_->host_); }
        void latencyChanged(base::Frames) noexcept override {
            // clap.latency lets the latency change only while the plug-in is being activated, so the
            // host hears of it from inside the activate() that follows; an active plug-in asks for
            // that restart. Calling changed() here, as this did until 2026-09-24, broke the rule.
            owner_->latencyPending_ = true;
            if (owner_->active_) {
                owner_->host_->request_restart(owner_->host_);
            }
        }
        void tailChanged(base::Frames) noexcept override {
            // clap.tail's changed() is [audio-thread]: the next block tells it.
            if (owner_->hostTail_ != nullptr) {
                owner_->owedTail_.store(true, std::memory_order_release);
            }
        }
        void requestParameterRescan(std::uint32_t flags) noexcept override {
            if (owner_->hostParams_ != nullptr) {
                owner_->owedRescan_.fetch_or(kRescanOwed | (flags == 0 ? kRescanUnspecified : flags), std::memory_order_acq_rel);
                owner_->tellHost();
            }
        }
        void stateDirty() noexcept override {
            if (owner_->hostState_ != nullptr) {
                owner_->owedDirty_.store(true, std::memory_order_release);
                owner_->tellHost();
            }
        }
        void requestMainThreadCallback() noexcept override { owner_->host_->request_callback(owner_->host_); }
        void requestFlush() noexcept override {
            if (owner_->hostParams_ != nullptr) {
                owner_->hostParams_->request_flush(owner_->host_);
            }
        }
        void requestResize(std::uint32_t width, std::uint32_t height) noexcept override {
            if (!owner_->initialised_.load(std::memory_order_acquire)) {
                return; // no editor can exist yet, and the size would reach the first one late
            }
#if KEEL_HAS_UI
            if (owner_->negotiatingEditor_ && owner_->onHostsMainThread()) {
                return; // asked from inside request_resize: dropped, as requestEditorPixels always has
            }
#endif
            owner_->owedResize_.store(kResizeOwed | (static_cast<std::uint64_t>(width & 0x7FFFFFFFu) << 32) | height, std::memory_order_release);
            owner_->tellHost();
        }

    private:
        Plugin* owner_;
    };

    // ---- lookups -------------------------------------------------------------------------------------
    [[nodiscard]] std::uint32_t indexOf(clap_id id) const noexcept {
        std::size_t low = 0;
        std::size_t high = ids_.size();
        while (low < high) {
            const std::size_t mid = (low + high) / 2;
            if (ids_[mid].first < id) {
                low = mid + 1;
            } else if (ids_[mid].first > id) {
                high = mid;
            } else {
                return ids_[mid].second;
            }
        }
        return kNone;
    }

    [[nodiscard]] const processor::BusSpec* busAt(bool isInput, std::uint32_t index, std::uint32_t* specIndex = nullptr) const noexcept {
        const processor::BusDirection direction = isInput ? processor::BusDirection::Input : processor::BusDirection::Output;
        std::uint32_t seen = 0;
        for (std::uint32_t i = 0; i < definition_->spec->buses.size(); ++i) {
            const processor::BusSpec& bus = definition_->spec->buses[i];
            if (bus.direction != direction) {
                continue;
            }
            if (seen == index) {
                if (specIndex != nullptr) {
                    *specIndex = i;
                }
                return &bus;
            }
            ++seen;
        }
        return nullptr;
    }

    [[nodiscard]] std::uint32_t ordinalOf(std::uint32_t specIndex) const noexcept {
        const processor::BusDirection direction = definition_->spec->buses[specIndex].direction;
        std::uint32_t ordinal = 0;
        for (std::uint32_t i = 0; i < specIndex; ++i) {
            ordinal += definition_->spec->buses[i].direction == direction ? 1u : 0u;
        }
        return ordinal;
    }

    void assertMainThread() const noexcept {
        KEEL_ASSERT(hostThreadCheck_ == nullptr || hostThreadCheck_->is_main_thread(host_));
    }

    /// The control mutex held by one of this adapter's own entry points, on the main thread. Each of them
    /// calls deliverToHost once it has let go, so what is owed meanwhile needs no main-thread callback.
    struct OwnLock {
        explicit OwnLock(Plugin& plugin) noexcept : plugin_(plugin), lock_(plugin.instance_->controlMutex()) { ++plugin_.ownLocks_; }
        ~OwnLock() { --plugin_.ownLocks_; }
        OwnLock(const OwnLock&) = delete;
        OwnLock& operator=(const OwnLock&) = delete;

        /// The same, for a mutex a tick took with TryLock.
        struct Tried {
            explicit Tried(Plugin& plugin) noexcept : plugin_(plugin) { ++plugin_.ownLocks_; }
            ~Tried() { --plugin_.ownLocks_; }
            Tried(const Tried&) = delete;
            Tried& operator=(const Tried&) = delete;
            Plugin& plugin_;
        };

    private:
        Plugin& plugin_;
        base::LockGuard lock_;
    };

    /// Whether this is the host's main thread: as its clap.thread-check says, or else the thread that
    /// called init(), which clap makes the main thread.
    [[nodiscard]] bool onHostsMainThread() const noexcept {
        if (hostThreadCheck_ != nullptr) {
            return hostThreadCheck_->is_main_thread(host_);
        }
        return base::currentThreadId() == mainThread_;
    }

    // ---- what the host is owed ----------------------------------------------------------------------------
    /// Any thread, after owing something (Link): tells the host now where deliverToHost can - the main
    /// thread, the control mutex not held here - and otherwise asks for the main-thread callback that
    /// will (onMainThread), once until it comes. Inside a delivery, the delivery under way tells it.
    void tellHost() noexcept {
        if (!initialised_.load(std::memory_order_acquire)) {
            return;
        }
        if (onHostsMainThread()) {
            if (!instance_->controlMutex().heldByThisThread()) {
                deliverToHost();
                return;
            }
            if (ownLocks_ > 0) {
                return; // one of this adapter's entry points holds it, and delivers once it lets go
            }
        }
        if (!serviceCallbackAsked_.exchange(true, std::memory_order_acq_rel)) {
            host_->request_callback(host_);
        }
    }

    /// Main thread, control mutex free: tells the host what it is owed, a rescan, then a dirty state,
    /// then the last editor size asked for; elsewhere it does nothing and the callback tellHost asked
    /// for delivers. Never re-entered: what is owed during a delivery - by a host that pumps, sets a
    /// state or deactivates inside a call - is told by the same delivery, after what it is telling now.
    /// A rescan that needs CLAP_PARAM_RESCAN_ALL waits while the plug-in is active, and the host is asked
    /// once for the restart whose deactivate() delivers it.
    void deliverToHost() noexcept {
        if (delivering_ || !initialised_.load(std::memory_order_acquire) || !onHostsMainThread() ||
            instance_->controlMutex().heldByThisThread()) {
            return;
        }
        delivering_ = true;
        for (;;) {
            bool told = false;
            const std::uint32_t rescan = owedRescan_.exchange(0, std::memory_order_acq_rel);
            if (rescan != 0) {
                const clap_param_rescan_flags flags = rescanFlagsOf(rescan & ~kRescanOwed);
                if (flags == CLAP_PARAM_RESCAN_ALL && active_) {
                    owedRescan_.fetch_or(rescan, std::memory_order_acq_rel);
                    if (!rescanRestartAsked_) {
                        rescanRestartAsked_ = true;
                        host_->request_restart(host_);
                    }
                } else {
                    rescanRestartAsked_ = false;
                    if (hostParams_ != nullptr) {
                        hostParams_->rescan(host_, flags);
                    }
                    told = true;
                }
            }
            if (owedDirty_.exchange(false, std::memory_order_acq_rel)) {
                if (hostState_ != nullptr) {
                    hostState_->mark_dirty(host_);
                }
                told = true;
            }
            const std::uint64_t resize = owedResize_.exchange(0, std::memory_order_acq_rel);
            if (resize != 0) {
                editorResizeRequested(static_cast<std::uint32_t>((resize & ~kResizeOwed) >> 32), static_cast<std::uint32_t>(resize));
                told = true;
            }
            if (!told) {
                break;
            }
        }
        delivering_ = false;
    }

    // ---- event translation -----------------------------------------------------------------------------
    void translateIn(const clap_input_events_t* in, std::uint32_t frames) noexcept {
        eventsIn_.clear();
        if (in == nullptr) {
            return;
        }
        const std::uint32_t count = in->size(in);
        for (std::uint32_t i = 0; i < count; ++i) {
            const clap_event_header_t* header = in->get(in, i);
            if (header == nullptr || header->space_id != CLAP_CORE_EVENT_SPACE_ID) {
                continue;
            }
            const base::Frames frame = frames == 0 ? base::Frames{0} : std::min<base::Frames>(header->time, frames - 1);
            switch (header->type) {
            case CLAP_EVENT_NOTE_ON: {
                const auto& e = *reinterpret_cast<const clap_event_note_t*>(header);
                static_cast<void>(eventsIn_.push(events::Event::makeNoteOn(frame, noteIdOf(e.note_id, e.port_index, e.channel, e.key),
                                                                          static_cast<float>(e.velocity))));
                break;
            }
            case CLAP_EVENT_NOTE_OFF: {
                const auto& e = *reinterpret_cast<const clap_event_note_t*>(header);
                static_cast<void>(eventsIn_.push(events::Event::makeNoteOff(frame, noteIdOf(e.note_id, e.port_index, e.channel, e.key),
                                                                           static_cast<float>(e.velocity))));
                break;
            }
            case CLAP_EVENT_NOTE_CHOKE: {
                const auto& e = *reinterpret_cast<const clap_event_note_t*>(header);
                static_cast<void>(eventsIn_.push(events::Event::makeNoteChoke(frame, noteIdOf(e.note_id, e.port_index, e.channel, e.key))));
                break;
            }
            case CLAP_EVENT_NOTE_EXPRESSION: {
                const auto& e = *reinterpret_cast<const clap_event_note_expression_t*>(header);
                static_cast<void>(eventsIn_.push(events::Event::makeExpression(frame, noteIdOf(e.note_id, e.port_index, e.channel, e.key),
                                                                              expressionKindOf(e.expression_id), e.value)));
                break;
            }
            case CLAP_EVENT_PARAM_VALUE:
            case CLAP_EVENT_PARAM_MOD: {
                const bool isValue = header->type == CLAP_EVENT_PARAM_VALUE;
                const auto& e = *reinterpret_cast<const clap_event_param_value_t*>(header);
                const std::uint32_t index = indexOf(e.param_id);
                if (index == kNone) {
                    break;
                }
                params::AutomationPoint point;
                point.frame = frame;
                point.param = index;
                point.value = static_cast<float>(isValue ? e.value : reinterpret_cast<const clap_event_param_mod_t*>(header)->amount);
                point.kind = isValue ? params::PointKind::Value : params::PointKind::Modulation;
                point.scope.noteId = e.note_id;
                point.scope.port = e.port_index;
                point.scope.channel = e.channel;
                point.scope.key = e.key;
                // The inbox counts what it cannot hold; reportDrops() turns a rise into a log line.
                static_cast<void>(instance_->automation().push(point));
                break;
            }
            case CLAP_EVENT_TRANSPORT: {
                // Block::transport is the transport at frame 0 (events/transport.hpp; CLAP's
                // process->transport describes sample 0 too): an update later in the block goes
                // to the event stream at its frame only, and one at frame 0 is the block's.
                const auto& e = *reinterpret_cast<const clap_event_transport_t*>(header);
                const events::Transport at = transportOf(e, sampleRate_, position_ + static_cast<base::SamplePosition>(frame));
                if (header->time == 0) {
                    transport_ = at;
                    hasTransport_ = true;
                }
                static_cast<void>(eventsIn_.push(events::Event::makeTransport(frame, at)));
                break;
            }
            case CLAP_EVENT_MIDI: {
                const auto& e = *reinterpret_cast<const clap_event_midi_t*>(header);
                const std::uint8_t status = e.data[0] & 0xF0u;
                const std::uint8_t size = (status == 0xC0u || status == 0xD0u) ? 2u : 3u;
                static_cast<void>(eventsIn_.push(events::Event::makeMidi1(frame, e.data[0], e.data[1], e.data[2], size, e.port_index)));
                break;
            }
            case CLAP_EVENT_MIDI2: {
                const auto& e = *reinterpret_cast<const clap_event_midi2_t*>(header);
                events::UmpMessage ump;
                ump.words[0] = e.data[0];
                ump.words[1] = e.data[1];
                ump.words[2] = e.data[2];
                ump.words[3] = e.data[3];
                const std::uint8_t type = static_cast<std::uint8_t>(e.data[0] >> 28);
                ump.wordCount = (type == 0x0 || type == 0x1 || type == 0x2) ? 1u : ((type == 0x3 || type == 0x4) ? 2u : 4u);
                ump.port = e.port_index;
                static_cast<void>(eventsIn_.push(events::Event::makeUmp(frame, ump)));
                break;
            }
            default:
                break; // sysex and gestures from the host carry nothing the instance consumes yet
            }
        }
    }

    void translateOut(const clap_output_events_t* out, std::uint32_t frames) noexcept {
        if (out == nullptr) {
            return;
        }
        for (const events::Event& event : eventsOut_) {
            const std::uint32_t time = frames == 0 ? 0u : std::min<std::uint32_t>(event.frame, frames - 1);
            switch (event.kind) {
            case events::EventKind::NoteEnd:
            case events::EventKind::NoteOn:
            case events::EventKind::NoteOff:
            case events::EventKind::NoteChoke: {
                clap_event_note_t e{};
                e.header.size = sizeof(e);
                e.header.time = time;
                e.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
                e.header.type = static_cast<uint16_t>(event.kind == events::EventKind::NoteEnd ? CLAP_EVENT_NOTE_END
                                                      : event.kind == events::EventKind::NoteOn ? CLAP_EVENT_NOTE_ON
                                                      : event.kind == events::EventKind::NoteOff ? CLAP_EVENT_NOTE_OFF
                                                                                                  : CLAP_EVENT_NOTE_CHOKE);
                const events::NoteId* note = event.noteId();
                e.note_id = note != nullptr ? note->id : -1;
                e.port_index = note != nullptr ? note->port : -1;
                e.channel = note != nullptr ? note->channel : -1;
                e.key = note != nullptr ? note->key : -1;
                e.velocity = event.kind == events::EventKind::NoteOn ? static_cast<double>(event.noteOn.velocity)
                             : event.kind == events::EventKind::NoteOff ? static_cast<double>(event.noteOff.velocity) : 0.0;
                static_cast<void>(out->try_push(out, &e.header));
                break;
            }
            case events::EventKind::NoteExpression: {
                clap_event_note_expression_t e{};
                e.header.size = sizeof(e);
                e.header.time = time;
                e.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
                e.header.type = CLAP_EVENT_NOTE_EXPRESSION;
                e.expression_id = expressionIdOf(event.expression.kind);
                e.note_id = event.expression.note.id;
                e.port_index = event.expression.note.port;
                e.channel = event.expression.note.channel;
                e.key = event.expression.note.key;
                e.value = event.expression.value;
                static_cast<void>(out->try_push(out, &e.header));
                break;
            }
            case events::EventKind::Midi1: {
                clap_event_midi_t e{};
                e.header.size = sizeof(e);
                e.header.time = time;
                e.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
                e.header.type = CLAP_EVENT_MIDI;
                e.port_index = event.midi1.port;
                e.data[0] = event.midi1.bytes[0];
                e.data[1] = event.midi1.bytes[1];
                e.data[2] = event.midi1.bytes[2];
                static_cast<void>(out->try_push(out, &e.header));
                break;
            }
            default:
                break;
            }
        }
        eventsOut_.clear();
    }

    /// Editor edits (values and gestures) to the host. An event the host's queue refuses is not
    /// lost: the store keeps that parameter's remainder for the next block and counts the refusal,
    /// which reportDrops() logs (it was discarded silently until 2026-09-30).
    void drainEdits(const clap_output_events_t* out) noexcept {
        if (out == nullptr) {
            return;
        }
        const params::Table& table = instance_->parameters();
        instance_->bridge().drainEdits([&](const params::EditEvent& edit) noexcept -> bool {
            if (edit.param >= table.size()) {
                return true;
            }
            const clap_id id = table.at(edit.param).id.hash;
            if (edit.kind == params::EditEvent::Kind::Value) {
                clap_event_param_value_t e{};
                e.header.size = sizeof(e);
                e.header.time = 0;
                e.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
                e.header.type = CLAP_EVENT_PARAM_VALUE;
                e.header.flags = edit.doNotRecord ? static_cast<std::uint32_t>(CLAP_EVENT_DONT_RECORD) : 0u;
                e.param_id = id;
                e.note_id = -1;
                e.port_index = -1;
                e.channel = -1;
                e.key = -1;
                e.value = static_cast<double>(edit.plain);
                return out->try_push(out, &e.header);
            } else {
                clap_event_param_gesture_t e{};
                e.header.size = sizeof(e);
                e.header.time = 0;
                e.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
                e.header.type = static_cast<uint16_t>(edit.kind == params::EditEvent::Kind::GestureBegin ? CLAP_EVENT_PARAM_GESTURE_BEGIN
                                                                                                          : CLAP_EVENT_PARAM_GESTURE_END);
                e.param_id = id;
                return out->try_push(out, &e.header);
            }
        });
    }

    // ---- plugin callbacks --------------------------------------------------------------------------------
    static bool CLAP_ABI onInit(const clap_plugin_t* plugin) {
        Plugin& p = self(plugin);
        // A shipped bundle never aborts its host: a product that touches the audio thread the wrong
        // way costs its author a defect report, not the user every unsaved project open in the
        // DAW (docs/REALTIME_SAFETY.md RS-8). Tests and tools keep the aborting default.
        base::guard::setHandler(&base::guard::recordAndContinue);
        p.hostParams_ = static_cast<const clap_host_params_t*>(p.host_->get_extension(p.host_, CLAP_EXT_PARAMS));
        p.hostLatency_ = static_cast<const clap_host_latency_t*>(p.host_->get_extension(p.host_, CLAP_EXT_LATENCY));
        p.hostTail_ = static_cast<const clap_host_tail_t*>(p.host_->get_extension(p.host_, CLAP_EXT_TAIL));
        p.hostState_ = static_cast<const clap_host_state_t*>(p.host_->get_extension(p.host_, CLAP_EXT_STATE));
        p.hostThreadCheck_ = static_cast<const clap_host_thread_check_t*>(p.host_->get_extension(p.host_, CLAP_EXT_THREAD_CHECK));
        p.hostThreadPool_ = static_cast<const clap_host_thread_pool_t*>(p.host_->get_extension(p.host_, CLAP_EXT_THREAD_POOL));
        p.hostPresetLoad_ = static_cast<const clap_host_preset_load_t*>(p.host_->get_extension(p.host_, CLAP_EXT_PRESET_LOAD));
        if (p.hostPresetLoad_ == nullptr) {
            p.hostPresetLoad_ = static_cast<const clap_host_preset_load_t*>(p.host_->get_extension(p.host_, CLAP_EXT_PRESET_LOAD_COMPAT));
        }
#if KEEL_HAS_UI
        p.hostGui_ = static_cast<const clap_host_gui_t*>(p.host_->get_extension(p.host_, CLAP_EXT_GUI));
#endif
        p.pool_.plugin = &p;
        if (p.hostThreadPool_ != nullptr && p.pool_.contexts.empty()) {
            for (std::uint32_t i = 0; i < HostPool::kMaxTasks; ++i) {
                p.pool_.contexts.push_back(std::make_unique<rt::RealtimeThreadContext>(p.nrt_, rt::RealtimeThreadContext::Config{8 * 1024, 32}));
            }
        }
        // A model with Control work of its own (Model::serviceControl) gets it on a host timer, editor or
        // none. A host that keeps no timers gets it through on_main_thread, which process() asks for
        // about every 33 ms of audio (askForControlTick): only while it processes, then.
        p.hostTimers_ = static_cast<const clap_host_timer_support_t*>(p.host_->get_extension(p.host_, CLAP_EXT_TIMER_SUPPORT));
        if (p.instance_->servicesControl() && p.hostTimers_ != nullptr && p.controlTimer_ == CLAP_INVALID_ID) {
            clap_id id = CLAP_INVALID_ID;
            if (p.hostTimers_->register_timer(p.host_, kControlTickMilliseconds, &id)) {
                p.controlTimer_ = id;
            }
        }
        // From here the host can be told what it is owed (tellHost): clap's init() is on the main thread.
        p.mainThread_ = base::currentThreadId();
        p.initialised_.store(true, std::memory_order_release);
        return true;
    }

    static void CLAP_ABI onDestroy(const clap_plugin_t* plugin) {
        Plugin* p = &self(plugin);
        if (p->active_) {
            onDeactivate(plugin);
        }
        if (p->controlTimer_ != CLAP_INVALID_ID) {
            p->hostTimers_->unregister_timer(p->host_, p->controlTimer_);
            p->controlTimer_ = CLAP_INVALID_ID;
        }
#if KEEL_HAS_UI
        p->gui_.reset();
#endif
        delete p;
    }

    // ---- clap.timer-support ----------------------------------------------------------------------
    static void CLAP_ABI onTimer(const clap_plugin_t* plugin, clap_id timerId) {
        Plugin& p = self(plugin);
        p.assertMainThread();
        if (timerId == p.controlTimer_ && timerId != CLAP_INVALID_ID) {
            p.serviceControl();
        }
    }

    /// Main thread: the model's own Control work under the control mutex, as every Control entry
    /// point runs, then what it owes the host told with the mutex free, then a flush asked of the host
    /// for the edits it made. The mutex is tried, never waited for: a tick it is busy for is skipped,
    /// and the next tick does the work.
    void serviceControl() noexcept {
        {
            const TryLock lock(instance_->controlMutex());
            if (lock) {
                const OwnLock::Tried own(*this);
                instance_->serviceControl();
            }
        }
        deliverToHost();
        askForFlushIfEditsWait();
    }

#if KEEL_HAS_UI
    // ---- clap.gui ------------------------------------------------------------------------------
    static bool CLAP_ABI guiIsApiSupported(const clap_plugin_t*, const char* api, bool isFloating) {
        return api != nullptr && std::strcmp(api, CLAP_WINDOW_API_WIN32) == 0 && !isFloating;
    }
    static bool CLAP_ABI guiGetPreferredApi(const clap_plugin_t*, const char** api, bool* isFloating) {
        if (api != nullptr) {
            *api = CLAP_WINDOW_API_WIN32;
        }
        if (isFloating != nullptr) {
            *isFloating = false;
        }
        return true;
    }
    static bool CLAP_ABI guiCreate(const clap_plugin_t* plugin, const char* api, bool isFloating) {
        Plugin& p = self(plugin);
        p.assertMainThread();
        if (!guiIsApiSupported(plugin, api, isFloating) || p.definition_->createEditor == nullptr) {
            return false;
        }
        p.gui_ = std::make_unique<Gui>(p.nrt_, *p.instance_, p.definition_->createEditor, p);
        if (!p.gui_->ok()) {
            p.gui_.reset();
            return false;
        }
        return true;
    }
    static void CLAP_ABI guiDestroy(const clap_plugin_t* plugin) {
        Plugin& p = self(plugin);
        p.assertMainThread();
        p.pendingEditorResize_ = false;
        p.pendingEditorAsk_ = false;
        p.editorAsked_ = {};
        p.editorFrameSeen_ = {};
        if (p.inEditorCallback_ > 0 && p.gui_ != nullptr) {
            // Destroyed from inside a call the editor's own window is making (a size asked of the
            // host from a change of scale): the editor outlives that call and goes when it returns.
            if (p.gui_->window != nullptr) {
                p.gui_->window->setListener(nullptr);
                p.gui_->window->hide();
            }
            p.retiredEditors_.push_back(std::move(p.gui_));
        } else {
            p.gui_.reset();
        }
    }
    static bool CLAP_ABI guiSetScale(const clap_plugin_t* plugin, double scale) {
        // Answers get_size until the editor has a parent to ask; the window then reads its monitor.
        if (!(scale > 0.0) || scale > 16.0) {
            return false;
        }
        self(plugin).hostScale_ = static_cast<float>(scale);
        return true;
    }
    static bool CLAP_ABI guiGetSize(const clap_plugin_t* plugin, uint32_t* width, uint32_t* height) {
        Plugin& p = self(plugin);
        if (p.gui_ == nullptr || width == nullptr || height == nullptr) {
            return false;
        }
        if (p.gui_->window == nullptr) {
            p.fitEditorRoom(nullptr); // at the scale the host has given by now
        }
        // Parented, the size is the window's own: what the host allocated, which is what it must
        // hear back. Before that, the size the editor would open at.
        const ui::PixelSize size = p.shownEditorPixels();
        *width = size.width;
        *height = size.height;
        return true;
    }
    static bool CLAP_ABI guiCanResize(const clap_plugin_t* plugin) {
        const Plugin& p = self(plugin);
        return p.gui_ != nullptr && p.gui_->sizing.resizable();
    }
    static bool CLAP_ABI guiGetResizeHints(const clap_plugin_t* plugin, clap_gui_resize_hints_t* hints) {
        const Plugin& p = self(plugin);
        if (p.gui_ == nullptr || hints == nullptr || !p.gui_->sizing.resizable()) {
            return false;
        }
        const ui::EditorSizing& sizing = p.gui_->sizing;
        const ui::Size lowest = sizing.minimumClient();
        const ui::Size highest = sizing.maximumClient();
        hints->can_resize_horizontally = highest.width <= 0.0f || highest.width > lowest.width;
        hints->can_resize_vertically = highest.height <= 0.0f || highest.height > lowest.height;
        hints->preserve_aspect_ratio = sizing.keepsAspectRatio();
        const ui::PixelSize ratio = sizing.aspectRatio();
        hints->aspect_ratio_width = ratio.width;
        hints->aspect_ratio_height = ratio.height;
        return true;
    }
    static bool CLAP_ABI guiAdjustSize(const clap_plugin_t* plugin, uint32_t* width, uint32_t* height) {
        const Plugin& p = self(plugin);
        if (p.gui_ == nullptr || width == nullptr || height == nullptr) {
            return false;
        }
        const ui::PixelSize fitted = p.gui_->sizing.fit({*width, *height}, p.editorScale());
        *width = fitted.width;
        *height = fitted.height;
        return true;
    }
    static bool CLAP_ABI guiSetSize(const clap_plugin_t* plugin, uint32_t width, uint32_t height) {
        Plugin& p = self(plugin);
        p.assertMainThread();
        if (p.gui_ == nullptr) {
            return false;
        }
        // A size no window can have is refused before anything changes.
        if (width == 0 || height == 0 || width > ui::EditorSizing::kMaximumPixels || height > ui::EditorSizing::kMaximumPixels) {
            return false;
        }
        const ui::PixelSize given{width, height};
        if (p.gui_->window == nullptr && !(p.gui_->sizing.fit(given, p.editorScale()) == given)) {
            // Not parented: no window to give the size to, and not a size the editor would open at.
            return false;
        }
        p.editorSizedByHost_ = true;
        // The window takes exactly what the host sets, whatever the policy would have chosen, so that
        // it covers the host's frame (docs/adr/0047, "The host's allocation"). Until 2026-11-11 it
        // took the closest allowed size and said yes, which left a host that had not asked
        // adjust_size first with a frame its editor did not fill. Only a change is a choice: a host
        // confirming the size the editor has records nothing, or an editor that opened within its
        // monitor's room would be pinned to that monitor in the project.
        p.takeEditorPixels(given, !p.editorQuiet_ && !(given == p.shownEditorPixels()));
        return true;
    }
    static bool CLAP_ABI guiSetParent(const clap_plugin_t* plugin, const clap_window_t* window) {
        Plugin& p = self(plugin);
        p.assertMainThread();
        if (p.gui_ == nullptr || window == nullptr || window->api == nullptr ||
            std::strcmp(window->api, CLAP_WINDOW_API_WIN32) != 0 || window->win32 == nullptr) {
            return false;
        }
        const ui::PixelSize announced = p.gui_->sizing.pixels(p.gui_->geometry, p.editorScale());
        ui::platform::WindowOptions options;
        options.parent = window->win32;
        options.size = ui::EditorSizing::client(p.gui_->geometry);
        if (p.gui_->sizing.resizing() == ui::Resizing::Zoom) {
            options.contentSize = p.gui_->sizing.preferred();
        }
        options.visible = false;
        options.tickIntervalMs = 33;
        auto created = ui::platform::Window::create(p.nrt_, options, p.gui_->editor->scene(), *p.gui_->renderer);
        if (!created.ok()) {
            return false;
        }
        p.gui_->window = std::move(created.value());
        p.gui_->window->setListener(p.gui_.get());
        // The window measured its parent's monitor exactly, and an editor with nothing recorded now
        // takes that monitor's room. When that is not the size get_size answered with, the host sized
        // its frame for another: it is asked for this one on its next main-thread turn rather than from
        // inside set_parent.
        p.editorAsked_ = {};
        p.editorAsks_ = kEditorAsksInARow;
        p.editorFrameSeen_ = {};
        p.pendingEditorAsk_ = false;
        p.fitEditorRoom(window->win32);
        const ui::PixelSize pixels = p.gui_->sizing.pixels(p.gui_->geometry, p.editorScale());
        p.applyEditorPixels(pixels, false);
        if (!(pixels == announced)) {
            p.pendingEditorResize_ = true;
            p.host_->request_callback(p.host_);
        } else {
            // And then the frame the host actually made is the size the window has, whatever
            // get_size said: a host may have built it from a remembered size, or another version's.
            // When the size announced was itself stale the host is asked for this one first, and
            // the frame is read after its answer (onMainThread).
            p.followEditorFrame(true);
        }
        return true;
    }

    /// The device pixels the editor is shown at: its window's while it has one, which are the host's
    /// allocation and may be a size the policy would not choose; else its geometry's.
    [[nodiscard]] ui::PixelSize shownEditorPixels() const noexcept {
        if (gui_->window != nullptr) {
            return {gui_->window->pixelWidth(), gui_->window->pixelHeight()};
        }
        return editorPixels();
    }

    /// Records the editor's geometry in the instance's state, which only a size a person or the
    /// product chose should do: a size merely carried to another scale is not a choice, and saving
    /// it would pin a project to a product's old preferred size.
    void recordEditorGeometry() {
        instance_->setEditorState({gui_->geometry.layout.width, gui_->geometry.layout.height, gui_->geometry.zoom});
        gui_->fitting = false;
    }

    /// The host has given the editor `allocated` device pixels: through set_size, or by sizing the
    /// window the editor sits in. The window takes exactly that. The geometry becomes the allowed
    /// size nearest to it, and `remember` records that geometry: what a person chose by dragging
    /// the host's frame, held to the policy. For an allocation the policy would change the host is
    /// also asked for the allowed size - on its next main-thread turn, as clap.gui's requests go,
    /// never from inside the host's own call - once for each such allocation, and a bounded number
    /// of times in a row.
    void takeEditorPixels(ui::PixelSize allocated, bool remember) {
        const float scale = editorScale();
        const ui::PixelSize fitted = gui_->sizing.fit(allocated, scale);
        if (gui_->window != nullptr && (gui_->window->pixelWidth() != allocated.width || gui_->window->pixelHeight() != allocated.height)) {
            gui_->window->setPixelSize(allocated.width, allocated.height);
        }
        gui_->geometry = gui_->sizing.geometry(fitted, scale);
        if (remember && gui_->sizing.resizable()) {
            recordEditorGeometry(); // the allowed size nearest what was chosen, never the rectangle itself
        }
        if (fitted == allocated) {
            editorAsked_ = {};
            editorAsks_ = kEditorAsksInARow;
            pendingEditorAsk_ = false;
            return;
        }
        if (negotiatingEditor_ || gui_->window == nullptr || hostGui_ == nullptr || hostGui_->request_resize == nullptr) {
            return;
        }
        if ((allocated == editorAsked_.pixels && scale == editorAsked_.scale) || editorAsks_ == 0) {
            return; // this allocation was answered already, or the host keeps sending others
        }
        --editorAsks_;
        editorAsked_ = {allocated, scale};
        pendingEditorAsk_ = true;
        host_->request_callback(host_);
    }

    /// Holds the editor's window to the frame the host made for it: the client area of the window it
    /// sits in. A host need not say when it sizes that frame, so the frame itself is read, when the
    /// editor is parented (`opening`) and on every tick. A frame that changed between two ticks at
    /// one scale is somebody dragging it, which is a choice; a frame found at another size on
    /// opening, or after the scale changed, is not.
    void followEditorFrame(bool opening) {
        if (gui_ == nullptr || gui_->window == nullptr || negotiatingEditor_) {
            return;
        }
        const ui::platform::ClientArea area = ui::platform::parentClientArea(gui_->window->nativeHandle());
        if (area.width == 0 || area.height == 0 || area.width > ui::EditorSizing::kMaximumPixels ||
            area.height > ui::EditorSizing::kMaximumPixels) {
            return; // no frame to read, or one no window can match
        }
        const ui::PixelSize frame{area.width, area.height};
        const float scale = editorScale();
        const bool dragged =
            !opening && editorFrameSeen_.pixels.width != 0 && !(frame == editorFrameSeen_.pixels) && scale == editorFrameSeen_.scale;
        editorFrameSeen_ = {frame, scale};
        if (frame == shownEditorPixels()) {
            return;
        }
        takeEditorPixels(frame, dragged);
    }

    /// Device pixels per device-independent pixel: the window's monitor once parented, before that
    /// the host's set_scale or the system's.
    [[nodiscard]] float editorScale() const noexcept {
        if (gui_ != nullptr && gui_->window != nullptr) {
            return gui_->window->dpiScale();
        }
        return hostScale_ > 0.0f ? hostScale_ : ui::platform::systemScale();
    }

    /// The device pixels the editor has, at the scale it is shown at.
    [[nodiscard]] ui::PixelSize editorPixels() const noexcept { return gui_->sizing.pixels(gui_->geometry, editorScale()); }

    /// An editor with nothing recorded takes the room of the monitor nearest `window`, the host's
    /// parent or the editor's own window; with none yet, the monitor the host most likely opens it on.
    /// The room is the monitor's work area less what a host's frame takes (ui::EditorSizing::room).
    void fitEditorRoom(void* window) noexcept {
        if (gui_ == nullptr || !gui_->fitting) {
            return;
        }
        const float scale = editorScale();
        const ui::platform::WorkArea area = ui::platform::workArea(window);
        gui_->geometry = gui_->sizing.opening({}, ui::EditorSizing::room({area.width, area.height}, scale), scale);
    }

    /// Gives the editor `fitted` device pixels of its own accord: a size its policy allows, for its
    /// geometry and its window both. What the host allocates goes through takeEditorPixels instead.
    void applyEditorPixels(ui::PixelSize fitted, bool remember) {
        gui_->geometry = gui_->sizing.geometry(fitted, editorScale());
        if (gui_->window != nullptr && (gui_->window->pixelWidth() != fitted.width || gui_->window->pixelHeight() != fitted.height)) {
            gui_->window->setPixelSize(fitted.width, fitted.height);
        }
        if (remember && gui_->sizing.resizable()) {
            recordEditorGeometry();
        }
    }

    /// Asks the host for `fitted` device pixels (clap.gui's request_resize); true when the host said
    /// yes and the editor is still there. A host that calls set_size inside the request has said
    /// what the window takes. One that says yes without it gets the window at what its frame now
    /// measures - a host may resize later, and the next tick then follows - or at the size it agreed
    /// to where no frame can be read. A size the product asked for (`remember`) is recorded even when
    /// the editor already had it. Never re-entered: a request made while one is in flight is dropped.
    bool requestEditorPixels(ui::PixelSize fitted, bool remember) {
        if (gui_ == nullptr || hostGui_ == nullptr || hostGui_->request_resize == nullptr || negotiatingEditor_) {
            return false;
        }
        const Gui* const editor = gui_.get();
        const bool wasQuiet = editorQuiet_;
        editorQuiet_ = !remember;
        negotiatingEditor_ = true;
        editorSizedByHost_ = false;
        const bool accepted = hostGui_->request_resize(host_, fitted.width, fitted.height);
        const bool sized = editorSizedByHost_;
        negotiatingEditor_ = false;
        editorQuiet_ = wasQuiet;
        if (gui_.get() != editor || !accepted) {
            return false; // refused, or the host destroyed the editor inside the call
        }
        if (!sized) {
            ui::PixelSize given = fitted;
            if (gui_->window != nullptr) {
                const ui::platform::ClientArea area = ui::platform::parentClientArea(gui_->window->nativeHandle());
                if (area.width != 0 && area.height != 0 && area.width <= ui::EditorSizing::kMaximumPixels &&
                    area.height <= ui::EditorSizing::kMaximumPixels) {
                    given = {area.width, area.height};
                }
            }
            takeEditorPixels(given, false);
        }
        if (remember && gui_->sizing.resizable() && gui_->sizing.fit(shownEditorPixels(), editorScale()) == shownEditorPixels()) {
            recordEditorGeometry();
        }
        return true;
    }
    static bool CLAP_ABI guiSetTransient(const clap_plugin_t*, const clap_window_t*) { return false; }
    static void CLAP_ABI guiSuggestTitle(const clap_plugin_t*, const char*) {}
    static bool CLAP_ABI guiShow(const clap_plugin_t* plugin) {
        Plugin& p = self(plugin);
        if (p.gui_ == nullptr || p.gui_->window == nullptr) {
            return false;
        }
        p.gui_->window->show();
        return true;
    }
    static bool CLAP_ABI guiHide(const clap_plugin_t* plugin) {
        Plugin& p = self(plugin);
        if (p.gui_ == nullptr || p.gui_->window == nullptr) {
            return false;
        }
        p.gui_->window->hide();
        return true;
    }
#endif

    static bool CLAP_ABI onActivate(const clap_plugin_t* plugin, double sampleRate, uint32_t minFrames, uint32_t maxFrames) {
        Plugin& p = self(plugin);
        p.assertMainThread();
        bool tellLatency = false;
        bool activated = false;
        {
            const OwnLock lock(p);
            activated = p.activateLocked(sampleRate, minFrames, maxFrames, tellLatency);
        }
        if (tellLatency && p.hostLatency_ != nullptr) {
            // The one place clap.latency allows it: while being activated, which this still is. Told
            // with the control mutex free, as everything the host hears.
            p.hostLatency_->changed(p.host_);
        }
        p.deliverToHost();
        return activated;
    }

    /// activate()'s work, with the control mutex held. `tellLatency`: the host is to hear of a latency
    /// change once the mutex is free.
    bool activateLocked(double sampleRate, uint32_t minFrames, uint32_t maxFrames, bool& tellLatency) {
        Plugin& p = *this;
        if (p.active_ || sampleRate <= 0.0 || maxFrames == 0) {
            return false;
        }
        const processor::Spec& spec = *p.definition_->spec;
        // Port activation is the host's, through clap.audio-ports-activation, and is fixed for the
        // activation that follows (ADR-0049 rule 1). A port nobody deactivated is active, as the
        // extension says ports start out.
        p.busConfigs_.clear();
        p.busActive_.resize(spec.buses.size(), 1u);
        for (std::size_t i = 0; i < spec.buses.size(); ++i) {
            p.busConfigs_.push_back(processor::BusConfig{spec.buses[i].defaultLayout(), p.busActive_[i] != 0u});
        }
        processor::Configure configure;
        configure.sampleRate = sampleRate;
        configure.sampleFormat = audio::SampleFormat::Float32;
        configure.minFrames = std::max<uint32_t>(minFrames, 1u);
        configure.maxFrames = maxFrames;
        configure.buses = p.busConfigs_;
        configure.mode = p.renderMode_;
        configure.nrt = &p.nrt_;
        // Configured again only if something the model sized for changed: a host deactivates and
        // reactivates with nothing changed, and the model keeps what it built (Instance::configureIfChanged).
        if (!p.instance_->configureIfChanged(configure).ok() || !p.instance_->activate().ok()) {
            return false;
        }
        if (p.latencyPending_) {
            p.latencyPending_ = false;
            tellLatency = true;
        }
        p.inputs_.clear();
        p.outputs_.clear();
        for (std::size_t i = 0; i < spec.buses.size(); ++i) {
            if (spec.buses[i].direction == processor::BusDirection::Input) {
                processor::InputBus bus;
                bus.layout = p.busConfigs_[i].layout;
                bus.active = p.busConfigs_[i].active;
                p.inputs_.push_back(bus);
            } else {
                processor::OutputBus bus;
                bus.layout = p.busConfigs_[i].layout;
                bus.active = p.busConfigs_[i].active;
                p.outputs_.push_back(bus);
            }
        }
        // The single-precision scratch a 64-bit buffer is converted through, sized here because
        // process() may not allocate. CLAP lets a host choose the width per port and per block, so
        // every port keeps its own run whether or not this host ever uses it.
        std::size_t narrowedChannels = 0;
        for (const processor::InputBus& bus : p.inputs_) {
            narrowedChannels += bus.layout.channelCount();
        }
        for (const processor::OutputBus& bus : p.outputs_) {
            narrowedChannels += bus.layout.channelCount();
        }
        p.narrowed_.assign(narrowedChannels * static_cast<std::size_t>(maxFrames), 0.0f);
        p.narrowedChannels_.assign(narrowedChannels, nullptr);
        for (std::size_t c = 0; c < narrowedChannels; ++c) {
            p.narrowedChannels_[c] = p.narrowed_.data() + c * static_cast<std::size_t>(maxFrames);
        }
        p.sampleRate_ = sampleRate;
        p.maxFrames_ = maxFrames;
        p.position_ = 0;
        p.hasTransport_ = false;
        p.configuredMode_ = configure.mode;
        // Without a host timer, process() asks for the control tick every this many frames.
        const bool tickFromProcess = p.instance_->servicesControl() && p.controlTimer_ == CLAP_INVALID_ID;
        p.controlTickFrames_ = tickFromProcess ? std::max<std::uint64_t>(1, static_cast<std::uint64_t>(sampleRate * kControlTickMilliseconds / 1000.0)) : 0;
        p.framesSinceControl_ = 0;
        p.active_ = true;
        return true;
    }

    static void CLAP_ABI onDeactivate(const clap_plugin_t* plugin) {
        Plugin& p = self(plugin);
        p.assertMainThread();
        {
            const OwnLock lock(p);
            if (!p.active_) {
                return;
            }
            p.instance_->deactivate();
            p.active_ = false;
            p.processing_ = false;
        }
        p.deliverToHost(); // a CLAP_PARAM_RESCAN_ALL that waited for this, among the rest
    }

    static bool CLAP_ABI onStartProcessing(const clap_plugin_t* plugin) {
        Plugin& p = self(plugin);
        if (!p.active_) {
            return false;
        }
        p.processing_ = true;
        return true;
    }

    static void CLAP_ABI onStopProcessing(const clap_plugin_t* plugin) { self(plugin).processing_ = false; }

    static void CLAP_ABI onReset(const clap_plugin_t* plugin) {
        Plugin& p = self(plugin);
        if (p.active_) {
            p.instance_->reset();
        }
    }

    static clap_process_status CLAP_ABI onProcess(const clap_plugin_t* plugin, const clap_process_t* process) {
        Plugin& p = self(plugin);
        if (!p.active_ || process == nullptr || process->frames_count > p.maxFrames_) {
            return CLAP_PROCESS_ERROR;
        }
        rt::RealtimeScope scope(p.context_);
        const std::uint32_t frames = process->frames_count;
        // Buses: the host's buffers in port order, viewed in place where they are already float
        // and through the scratch where the host chose doubles. Where the next port's run of
        // scratch starts; a port takes its layout's channels whether or not it uses them.
        std::size_t narrowedAt = 0;
        for (std::size_t i = 0; i < p.inputs_.size(); ++i) {
            processor::InputBus& bus = p.inputs_[i];
            float** narrowed = p.narrowedChannels_.data() + narrowedAt;
            narrowedAt += bus.layout.channelCount();
            const clap_audio_buffer_t* buffer = i < process->audio_inputs_count ? &process->audio_inputs[i] : nullptr;
            if (buffer != nullptr && (buffer->data32 != nullptr || buffer->data64 != nullptr)) {
                const std::uint32_t channels = std::min(buffer->channel_count, bus.layout.channelCount());
                if (buffer->data32 != nullptr) {
                    bus.audio = audio::View<const float>(const_cast<const float* const*>(buffer->data32), channels, frames);
                } else {
                    for (std::uint32_t c = 0; c < channels; ++c) {
                        const double* source = buffer->data64[c];
                        float* destination = narrowed[c];
                        for (std::uint32_t f = 0; f < frames; ++f) {
                            destination[f] = static_cast<float>(source[f]);
                        }
                    }
                    bus.audio = audio::View<const float>(narrowed, channels, frames);
                }
                bus.constantMask = static_cast<processor::ConstantMask>(buffer->constant_mask);
            } else {
                // The host passed no buffers for this port. Nothing is invented here: the instance
                // turns whatever is missing into silence at the configured width (ADR-0049).
                bus.audio = audio::View<const float>{};
                bus.constantMask = 0;
            }
        }
        for (std::size_t i = 0; i < p.outputs_.size(); ++i) {
            processor::OutputBus& bus = p.outputs_[i];
            float** narrowed = p.narrowedChannels_.data() + narrowedAt;
            narrowedAt += bus.layout.channelCount();
            const clap_audio_buffer_t* buffer = i < process->audio_outputs_count ? &process->audio_outputs[i] : nullptr;
            if (buffer != nullptr && (buffer->data32 != nullptr || buffer->data64 != nullptr)) {
                const std::uint32_t channels = std::min(buffer->channel_count, bus.layout.channelCount());
                bus.audio = audio::View<float>(buffer->data32 != nullptr ? buffer->data32 : narrowed, channels, frames);
                bus.constantMask = 0;
                bus.active = true;
            } else {
                bus.audio = audio::View<float>{};
                bus.constantMask = 0;
                bus.active = false;
            }
        }
        // Position: the host's steady time when it has one, else our own count.
        std::uint32_t flags = 0;
        if (process->steady_time >= 0) {
            p.position_ = process->steady_time;
            flags |= processor::FlagSteadyTime;
        }
        // The mode the model was configured with, never one set since: a block must not claim a
        // mode the model is not configured for.
        if (p.configuredMode_ == processor::RenderMode::Offline) {
            flags |= processor::FlagOffline;
        }
        if (process->transport != nullptr) {
            p.transport_ = transportOf(*process->transport, p.sampleRate_, p.position_);
            p.hasTransport_ = true;
        }
        p.translateIn(process->in_events, frames);
        p.eventsOut_.clear();

        processor::Block block;
        block.inputs = p.inputs_;
        block.outputs = p.outputs_;
        block.eventsIn = &p.eventsIn_;
        block.eventsOut = &p.eventsOut_;
        block.transport = p.hasTransport_ ? &p.transport_ : nullptr;
        block.frames = frames;
        block.position = p.position_;
        block.flags = flags;
        block.rt = &scope.token();
        block.workers = p.hostThreadPool_ != nullptr ? &p.pool_ : nullptr;
        const processor::ProcessStatus status = p.instance_->process(block);

        for (std::size_t i = 0; i < p.outputs_.size() && i < process->audio_outputs_count; ++i) {
            clap_audio_buffer_t& buffer = process->audio_outputs[i];
            const processor::OutputBus& bus = p.outputs_[i];
            if (buffer.data32 == nullptr && buffer.data64 != nullptr) {
                // Back out to the host's doubles. Every frame is written, a constant channel
                // included: what is in the host's buffer is last block's, and not ours to leave.
                for (std::uint32_t c = 0; c < bus.audio.numChannels(); ++c) {
                    const float* source = bus.audio.data(c);
                    double* destination = buffer.data64[c];
                    for (std::uint32_t f = 0; f < frames; ++f) {
                        destination[f] = static_cast<double>(source[f]);
                    }
                }
            }
            buffer.constant_mask = bus.constantMask;
        }
        p.position_ += frames;
        if (p.owedTail_.load(std::memory_order_relaxed) && p.owedTail_.exchange(false, std::memory_order_acq_rel)) {
            p.hostTail_->changed(p.host_); // clap.tail: [audio-thread]
        }
        p.translateOut(process->out_events, frames);
        p.drainEdits(process->out_events);
        p.reportDrops(scope.token().log());
        p.askForService();
        p.askForControlTick(frames);
        return statusOf(status);
    }

    /// Either thread: when the instance has Control work waiting (a latency the model reported), asks
    /// the host once for a main-thread callback, where onMainThread() runs it. request_callback is
    /// thread-safe in CLAP; the flag keeps it to one request until the callback comes.
    void askForService() noexcept {
        // A realtime log record waiting is Control work too: only the main thread drains the log.
        const bool work = instance_->serviceRequested() || context_.log().pending() > 0;
        if (work && !serviceCallbackAsked_.exchange(true, std::memory_order_acq_rel)) {
            host_->request_callback(host_);
        }
    }

    /// Audio thread: the control tick of a host that keeps no timers, asked for through
    /// request_callback about every 33 ms of audio; onMainThread() runs it. The flag keeps it to one
    /// request until the callback comes. Nothing to do when a timer serves the tick, or when the
    /// model has no Control work (controlTickFrames_ is 0 then).
    void askForControlTick(std::uint32_t frames) noexcept {
        if (controlTickFrames_ == 0) {
            return;
        }
        framesSinceControl_ += frames;
        if (framesSinceControl_ >= controlTickFrames_ && !controlCallbackAsked_.exchange(true, std::memory_order_acq_rel)) {
            framesSinceControl_ = 0;
            host_->request_callback(host_);
        }
    }

    /// Audio thread: one realtime log line whenever a block lost what the host sent - more events than
    /// the stream holds, or more automation points than the inbox holds. Both count their own drops and
    /// neither says so; the main thread writes the line to the log (RS-2: nothing is formatted here).
    void reportDrops(rt::RtLog& log) noexcept KEEL_RT {
        const std::uint64_t events = eventsIn_.dropped();
        if (events > eventsDroppedSeen_) {
            log.log(base::LogLevel::Warning,
                    "clap: a block brought more host events than the event stream holds; a = dropped "
                    "in this block, b = dropped since the plug-in was created",
                    static_cast<std::int64_t>(events - eventsDroppedSeen_), static_cast<std::int64_t>(events));
        }
        eventsDroppedSeen_ = events;
        const std::uint64_t automation = instance_->automation().dropped();
        if (automation > automationDroppedSeen_) {
            log.log(base::LogLevel::Warning,
                    "clap: a block brought more automation points than the inbox holds; a = dropped "
                    "in this block, b = dropped since the plug-in was created",
                    static_cast<std::int64_t>(automation - automationDroppedSeen_),
                    static_cast<std::int64_t>(automation));
        }
        automationDroppedSeen_ = automation;
        // Nothing is lost here - the refused edit waits for the next block - but a host whose queue
        // keeps refusing hears the editor late, which its author should be able to see.
        const std::uint64_t refused = instance_->bridge().refusedEdits();
        if (refused > editsRefusedSeen_) {
            log.log(base::LogLevel::Warning,
                    "clap: the host's output queue refused editor edits, which wait for the next block; a = "
                    "refused in this block, b = refused since the plug-in was created",
                    static_cast<std::int64_t>(refused - editsRefusedSeen_), static_cast<std::int64_t>(refused));
        }
        editsRefusedSeen_ = refused;
    }

    static void CLAP_ABI onMainThread(const clap_plugin_t* plugin) {
        Plugin& p = self(plugin);
#if KEEL_HAS_UI
        if (p.pendingEditorResize_) {
            // The size get_size answered with was stale: the host is asked for the one that holds
            // now, and then its frame is read, whatever it answered.
            p.pendingEditorResize_ = false;
            p.pendingEditorAsk_ = false;
            p.editorScaleChanged();
            p.followEditorFrame(true);
        } else if (p.pendingEditorAsk_) {
            // The host allocated a size the policy would change (takeEditorPixels): it is asked for
            // the allowed size nearest what the window has now.
            p.pendingEditorAsk_ = false;
            if (p.gui_ != nullptr && p.gui_->window != nullptr) {
                const ui::PixelSize shown = p.shownEditorPixels();
                const ui::PixelSize fitted = p.gui_->sizing.fit(shown, p.editorScale());
                if (!(fitted == shown)) {
                    static_cast<void>(p.requestEditorPixels(fitted, false));
                }
            }
        }
#endif
        // The control tick of a host that keeps no timers, which process() asks for (askForControlTick).
        // Running it on a callback asked for something else as well only makes a tick come early.
        if (p.controlTimer_ == CLAP_INVALID_ID && p.instance_->servicesControl()) {
            p.controlCallbackAsked_.store(false, std::memory_order_release);
            p.serviceControl();
        }
        bool polled = false;
        {
            const TryLock lock(p.instance_->controlMutex());
            if (lock) {
                const OwnLock::Tried own(p);
                static_cast<void>(p.instance_->bridge().poll());
                polled = true;
            }
        }
        // Outside the lock: service() calls the host, which may deactivate and reactivate the plug-in
        // from inside the call, and those take the lock; and so does what the host is owed.
        p.serviceCallbackAsked_.store(false, std::memory_order_release);
        p.deliverToHost();
        p.instance_->service();
        if (!polled && !p.serviceCallbackAsked_.exchange(true, std::memory_order_acq_rel)) {
            // Another thread, or this one further out, held the mutex: the poll is asked for again.
            p.host_->request_callback(p.host_);
        }
        // The realtime threads' log records reach the log here, on the one thread that drains them:
        // the process thread's (a block's dropped events among them) and each host worker's. Nothing
        // drained them before 2026-09-27, so every record a plug-in wrote was lost.
        p.context_.log().drain(p.nrt_);
        for (const auto& worker : p.pool_.contexts) {
            worker->log().drain(p.nrt_);
        }
    }

    // ---- params ----------------------------------------------------------------------------------------
    static uint32_t CLAP_ABI remoteControlsCount(const clap_plugin_t* plugin) {
        const Plugin& p = self(plugin);
        p.assertMainThread();
        return static_cast<uint32_t>(p.definition_->spec->controllerPages.size());
    }

    static bool CLAP_ABI remoteControlsGet(const clap_plugin_t* plugin, uint32_t index, clap_remote_controls_page_t* out) {
        static_assert(processor::ControllerPage::kSlots == CLAP_REMOTE_CONTROLS_COUNT);
        static_assert(processor::ControllerPage::kMaxLabelBytes + 1 == CLAP_NAME_SIZE);
        static_assert(processor::ControllerPage::kInvalidId == CLAP_INVALID_ID);
        const Plugin& p = self(plugin);
        p.assertMainThread();
        const auto pages = p.definition_->spec->controllerPages;
        if (out == nullptr || index >= pages.size()) {
            return false;
        }
        const processor::ControllerPage& page = pages[index];
        *out = {};
        out->page_id = page.id;
        copyText(out->page_name, sizeof(out->page_name), page.name);
        copyText(out->section_name, sizeof(out->section_name), page.section);
        for (std::size_t slot = 0; slot < page.parameters.size(); ++slot) {
            out->param_ids[slot] = page.parameters[slot].empty() ? CLAP_INVALID_ID : page.parameters[slot].hash;
        }
        // Static device pages never change on preset load and need no host notifications.
        out->is_for_preset = false;
        return true;
    }

    static uint32_t CLAP_ABI paramsCount(const clap_plugin_t* plugin) { return self(plugin).instance_->parameters().size(); }

    static bool CLAP_ABI paramsGetInfo(const clap_plugin_t* plugin, uint32_t index, clap_param_info_t* info) {
        Plugin& p = self(plugin);
        const params::Table& table = p.instance_->parameters();
        if (info == nullptr || index >= table.size()) {
            return false;
        }
        const params::Spec& spec = table.at(index);
        std::memset(info, 0, sizeof(*info));
        info->id = spec.id.hash;
        info->cookie = nullptr;
        clap_param_info_flags flags = 0;
        if (params::hasFlag(spec, params::Automatable)) {
            flags |= CLAP_PARAM_IS_AUTOMATABLE;
        }
        if (params::hasFlag(spec, params::HostModulatable)) {
            flags |= CLAP_PARAM_IS_MODULATABLE;
        }
        if (params::hasFlag(spec, params::PerNote)) {
            flags |= CLAP_PARAM_IS_AUTOMATABLE_PER_NOTE_ID | CLAP_PARAM_IS_AUTOMATABLE_PER_KEY | CLAP_PARAM_IS_AUTOMATABLE_PER_CHANNEL |
                     CLAP_PARAM_IS_AUTOMATABLE_PER_PORT;
            if (params::hasFlag(spec, params::HostModulatable)) {
                flags |= CLAP_PARAM_IS_MODULATABLE_PER_NOTE_ID | CLAP_PARAM_IS_MODULATABLE_PER_KEY | CLAP_PARAM_IS_MODULATABLE_PER_CHANNEL |
                         CLAP_PARAM_IS_MODULATABLE_PER_PORT;
            }
        }
        if (params::hasFlag(spec, params::Hidden)) {
            flags |= CLAP_PARAM_IS_HIDDEN;
        }
        if (params::hasFlag(spec, params::BypassParameter)) {
            flags |= CLAP_PARAM_IS_BYPASS;
        }
        const params::MappingKind kind = spec.mapping.kind;
        if (kind == params::MappingKind::Discrete || kind == params::MappingKind::Bool || kind == params::MappingKind::Enum) {
            flags |= CLAP_PARAM_IS_STEPPED;
        }
        if (kind == params::MappingKind::Enum) {
            flags |= CLAP_PARAM_IS_ENUM;
        }
        info->flags = flags;
        copyText(info->name, CLAP_NAME_SIZE, spec.name);
        copyText(info->module, CLAP_PATH_SIZE, table.groupName(spec.group));
        info->min_value = static_cast<double>(spec.mapping.minPlain());
        info->max_value = static_cast<double>(spec.mapping.maxPlain());
        info->default_value = static_cast<double>(params::defaultPlainSnapped(spec));
        return true;
    }

    static bool CLAP_ABI paramsGetValue(const clap_plugin_t* plugin, clap_id id, double* out) {
        Plugin& p = self(plugin);
        const std::uint32_t index = p.indexOf(id);
        if (out == nullptr || index == kNone) {
            return false;
        }
        *out = static_cast<double>(p.instance_->bridge().get(index));
        return true;
    }

    static bool CLAP_ABI paramsValueToText(const clap_plugin_t* plugin, clap_id id, double value, char* out, uint32_t capacity) {
        Plugin& p = self(plugin);
        const std::uint32_t index = p.indexOf(id);
        if (out == nullptr || capacity == 0 || index == kNone) {
            return false;
        }
        return p.instance_->bridge().format(index, static_cast<float>(value), out, capacity) > 0;
    }

    static bool CLAP_ABI paramsTextToValue(const clap_plugin_t* plugin, clap_id id, const char* text, double* out) {
        Plugin& p = self(plugin);
        const std::uint32_t index = p.indexOf(id);
        if (out == nullptr || text == nullptr || index == kNone) {
            return false;
        }
        float plain = 0.0f;
        if (!p.instance_->bridge().parse(index, text, plain)) {
            return false;
        }
        *out = static_cast<double>(plain);
        return true;
    }

    static void CLAP_ABI paramsFlush(const clap_plugin_t* plugin, const clap_input_events_t* in, const clap_output_events_t* out) {
        Plugin& p = self(plugin);
        if (!p.instance_->isConfigured()) {
            // Before activation there is no pipeline to apply points to: host values go straight
            // into the store (modulation has nothing to apply to yet); editor edits still go out.
            if (in != nullptr) {
                const std::uint32_t count = in->size(in);
                for (std::uint32_t i = 0; i < count; ++i) {
                    const clap_event_header_t* header = in->get(in, i);
                    if (header == nullptr || header->space_id != CLAP_CORE_EVENT_SPACE_ID || header->type != CLAP_EVENT_PARAM_VALUE) {
                        continue;
                    }
                    const auto& e = *reinterpret_cast<const clap_event_param_value_t*>(header);
                    const std::uint32_t index = p.indexOf(e.param_id);
                    if (index != kNone) {
                        p.instance_->bridge().setFromHost(index, static_cast<float>(e.value));
                    }
                }
            }
            p.drainEdits(out);
            return;
        }
        // Active, CLAP calls this on the audio thread, never alongside process(), and the model's
        // flush runs as its process() does: registered with the guard, denormals flushed (RS-11).
        // It ran with neither until 2026-09-23 - the host's floating-point mode, not Keel's - which
        // VST3's flush, a zero-frame process() inside the scope, never did.
        rt::RealtimeScope scope(p.context_);
        p.translateIn(in, 0);
        p.eventsOut_.clear();
        p.instance_->flush(p.eventsIn_, p.eventsOut_);
        p.translateOut(out, 0);
        p.drainEdits(out);
        p.askForService();
    }

    // ---- state -----------------------------------------------------------------------------------------
    static bool saveTo(Plugin& p, const clap_ostream_t* stream, processor::StateContext context) {
        p.assertMainThread();
        if (stream == nullptr) {
            return false;
        }
        std::vector<std::byte> bytes;
        {
            const OwnLock lock(p);
            bytes = p.instance_->saveBytes(context);
        }
        p.deliverToHost();
        // The host's stream is written with the control mutex free: a host may pump or wait inside it.
        std::size_t written = 0;
        while (written < bytes.size()) {
            const int64_t n = stream->write(stream, bytes.data() + written, bytes.size() - written);
            if (n <= 0) {
                return false;
            }
            written += static_cast<std::size_t>(n);
        }
        return true;
    }

    static bool loadFrom(Plugin& p, const clap_istream_t* stream, processor::StateContext context) {
        p.assertMainThread();
        if (stream == nullptr) {
            return false;
        }
        // The host's stream is read with the control mutex free: a host may pump or wait inside it.
        p.stateScratch_.clear();
        for (;;) {
            const std::size_t offset = p.stateScratch_.size();
            p.stateScratch_.resize(offset + kStateChunk);
            const int64_t n = stream->read(stream, p.stateScratch_.data() + offset, kStateChunk);
            if (n < 0) {
                return false;
            }
            p.stateScratch_.resize(offset + static_cast<std::size_t>(n));
            if (n == 0) {
                break;
            }
        }
        bool loaded = false;
        {
            const OwnLock lock(p);
            loaded = p.instance_->loadBytes(p.stateScratch_, context).ok();
#if KEEL_HAS_UI
            if (loaded && p.gui_ != nullptr && p.gui_->editor != nullptr) {
                // The state the host set is a new starting point; the steps that led to the old one no
                // longer describe anything (docs/UNDO.md).
                p.gui_->editor->history().clear();
            }
#endif
        }
        p.deliverToHost(); // the rescan the load asked for
        return loaded;
    }

    static bool CLAP_ABI stateSave(const clap_plugin_t* plugin, const clap_ostream_t* stream) {
        return saveTo(self(plugin), stream, processor::StateContext::Project);
    }
    static bool CLAP_ABI stateLoad(const clap_plugin_t* plugin, const clap_istream_t* stream) {
        return loadFrom(self(plugin), stream, processor::StateContext::Project);
    }
    static bool CLAP_ABI stateContextSave(const clap_plugin_t* plugin, const clap_ostream_t* stream, uint32_t contextType) {
        return saveTo(self(plugin), stream, contextOf(contextType));
    }
    static bool CLAP_ABI stateContextLoad(const clap_plugin_t* plugin, const clap_istream_t* stream, uint32_t contextType) {
        return loadFrom(self(plugin), stream, contextOf(contextType));
    }

    // ---- preset load (clap.preset-load; docs/PRESETS.md) ------------------------------------------------
    /// A preset file (the keel-preset envelope, a binary envelope or a bare state) from a file
    /// location; plugin (embedded) locations are the product's own browser's business. The host
    /// hears `loaded` or `on_error`, and the project turns dirty as after any state change.
    static bool CLAP_ABI presetLoadFromLocation(const clap_plugin_t* plugin, uint32_t locationKind, const char* location,
                                                const char* loadKey) {
        Plugin& p = self(plugin);
        p.assertMainThread();
        const char* failure = nullptr;
        if (locationKind == CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN) {
            // An embedded factory preset, addressed by the load key the discovery provider gave out (its name).
            const presets::FactoryPreset* preset =
                p.definition_->factoryPresets != nullptr && loadKey != nullptr
                    ? presets::findFactoryPreset(p.definition_->factoryPresets(), loadKey)
                    : nullptr;
            if (preset == nullptr) {
                failure = "no factory preset with that load key";
            } else {
                const OwnLock lock(p);
                const base::Status status = presets::loadBytes(*p.instance_, preset->bytes);
                if (!status.ok()) {
                    failure = status.error().message;
                }
            }
        } else if (locationKind != CLAP_PRESET_DISCOVERY_LOCATION_FILE || location == nullptr) {
            failure = "unsupported preset location";
        } else {
            const OwnLock lock(p);
            const std::string path = nativeFileLocation(location);
            const base::Status status = presets::loadFile(p.nrt_, *p.instance_, path.c_str());
            if (!status.ok()) {
                failure = status.error().message;
            }
        }
        p.deliverToHost(); // the rescan the load asked for, told with the control mutex free
        if (failure != nullptr) {
            if (p.hostPresetLoad_ != nullptr) {
                p.hostPresetLoad_->on_error(p.host_, locationKind, location, loadKey, 0, failure);
            }
            return false;
        }
        if (p.hostPresetLoad_ != nullptr) {
            p.hostPresetLoad_->loaded(p.host_, locationKind, location, loadKey);
        }
        if (p.hostState_ != nullptr) {
            p.hostState_->mark_dirty(p.host_);
        }
        return true;
    }

    // ---- latency, tail, render ---------------------------------------------------------------------------
    static uint32_t CLAP_ABI latencyGet(const clap_plugin_t* plugin) { return self(plugin).instance_->latency(); }
    static uint32_t CLAP_ABI tailGet(const clap_plugin_t* plugin) {
        // CLAP: any value of at least INT32_MAX means infinite. Translated by name rather than left to
        // the widths of Frames and uint32_t coinciding, which they do today.
        const base::Frames tail = self(plugin).instance_->tail();
        return tail == processor::kInfiniteTail ? 0xFFFFFFFFu : static_cast<uint32_t>(tail);
    }
    static bool CLAP_ABI renderHasHardRealtimeRequirement(const clap_plugin_t*) { return false; }
    static bool CLAP_ABI renderSet(const clap_plugin_t* plugin, clap_plugin_render_mode mode) {
        Plugin& p = self(plugin);
        if (mode != CLAP_RENDER_REALTIME && mode != CLAP_RENDER_OFFLINE) {
            return false;
        }
        const processor::RenderMode previous = p.renderMode_;
        p.renderMode_ = mode == CLAP_RENDER_OFFLINE ? processor::RenderMode::Offline : processor::RenderMode::Realtime;
        // Applied at the next activation. A host may set it while the plug-in is active (a bounce
        // begun or ended); the model stays configured for the mode it has, and the blocks keep
        // saying that mode. A model configured Offline may do heavy work inline, which must never
        // meet a realtime callback. So a change away from the configured mode asks the host to
        // restart, once, and the reactivation configures it (docs/PLUGIN_FORMATS.md §2).
        if (p.active_ && p.renderMode_ != previous && p.renderMode_ != p.configuredMode_) {
            p.host_->request_restart(p.host_);
        }
        return true;
    }

    // ---- ports -----------------------------------------------------------------------------------------
    static uint32_t CLAP_ABI audioPortsCount(const clap_plugin_t* plugin, bool isInput) {
        return self(plugin).definition_->spec->busCount(isInput ? processor::BusDirection::Input : processor::BusDirection::Output);
    }

    static bool CLAP_ABI audioPortsGet(const clap_plugin_t* plugin, uint32_t index, bool isInput, clap_audio_port_info_t* info) {
        Plugin& p = self(plugin);
        std::uint32_t specIndex = 0;
        const processor::BusSpec* bus = p.busAt(isInput, index, &specIndex);
        if (info == nullptr || bus == nullptr) {
            return false;
        }
        const processor::Spec& spec = *p.definition_->spec;
        std::memset(info, 0, sizeof(*info));
        info->id = index;
        copyText(info->name, CLAP_NAME_SIZE, bus->name);
        // Both widths, but they are not the same thing inside: Keel's engine is single-precision
        // throughout, so a 64-bit buffer is narrowed on the way in and widened on the way out, at
        // this boundary and nowhere else. It is what a host would otherwise do around us, and it
        // means a 64-bit chain can hold the plug-in instead of having to convert around it. There
        // is no PREFERS_64BITS here, because we do not.
        info->flags = (bus->kind == processor::BusKind::Main ? static_cast<std::uint32_t>(CLAP_AUDIO_PORT_IS_MAIN) : 0u) | CLAP_AUDIO_PORT_SUPPORTS_64BITS;
        const audio::ChannelLayout layout = bus->defaultLayout();
        info->channel_count = layout.channelCount();
        info->port_type = portTypeFor(layout);
        info->in_place_pair = CLAP_INVALID_ID;
        if (spec.has(processor::CapabilityInPlace)) {
            if (!isInput && bus->pairedWith != processor::BusSpec::kNoPair && bus->pairedWith < spec.buses.size()) {
                info->in_place_pair = p.ordinalOf(bus->pairedWith);
            } else if (isInput) {
                for (std::uint32_t i = 0; i < spec.buses.size(); ++i) {
                    if (spec.buses[i].direction == processor::BusDirection::Output && spec.buses[i].pairedWith == specIndex) {
                        info->in_place_pair = p.ordinalOf(i);
                        break;
                    }
                }
            }
        }
        return true;
    }

    // ---- port activation (clap.audio-ports-activation, ADR-0049) -------------------------------------
    static bool CLAP_ABI audioPortsCanActivateWhileProcessing(const clap_plugin_t*) {
        // Activation is part of the configuration a model is given, so it changes between
        // deactivate and activate and never inside a block (ADR-0049 rule 1).
        return false;
    }

    static bool CLAP_ABI audioPortsSetActive(const clap_plugin_t* plugin, bool isInput, uint32_t portIndex,
                                             bool isActive, uint32_t sampleSize) {
        Plugin& p = self(plugin);
        p.assertMainThread();
        static_cast<void>(sampleSize); // both widths are supported, and a host chooses per block
        std::uint32_t specIndex = 0;
        const processor::BusSpec* bus = p.busAt(isInput, portIndex, &specIndex);
        if (bus == nullptr || p.active_) {
            return false;
        }
        if (!isActive && !bus->optional) {
            return false; // only a port the product declared optional can be switched off
        }
        const processor::Spec& spec = *p.definition_->spec;
        if (p.busActive_.size() != spec.buses.size()) {
            p.busActive_.assign(spec.buses.size(), 1u);
        }
        p.busActive_[specIndex] = isActive ? 1u : 0u;
        return true;
    }

    static uint32_t CLAP_ABI notePortsCount(const clap_plugin_t* plugin, bool isInput) {
        const processor::Spec& spec = *self(plugin).definition_->spec;
        std::uint32_t count = 0;
        for (const processor::NotePortSpec& port : spec.notePorts) {
            count += port.direction == (isInput ? processor::BusDirection::Input : processor::BusDirection::Output) ? 1u : 0u;
        }
        return count;
    }

    static bool CLAP_ABI notePortsGet(const clap_plugin_t* plugin, uint32_t index, bool isInput, clap_note_port_info_t* info) {
        const processor::Spec& spec = *self(plugin).definition_->spec;
        const processor::BusDirection direction = isInput ? processor::BusDirection::Input : processor::BusDirection::Output;
        std::uint32_t seen = 0;
        for (const processor::NotePortSpec& port : spec.notePorts) {
            if (port.direction != direction) {
                continue;
            }
            if (seen == index) {
                if (info == nullptr) {
                    return false;
                }
                std::memset(info, 0, sizeof(*info));
                info->id = index;
                info->supported_dialects = dialectsToClap(port.dialects);
                info->preferred_dialect = dialectsToClap(port.preferredDialect);
                copyText(info->name, CLAP_NAME_SIZE, port.name);
                return true;
            }
            ++seen;
        }
        return false;
    }

    static const void* CLAP_ABI onGetExtension([[maybe_unused]] const clap_plugin_t* plugin, const char* id) {
        static const clap_plugin_params_t kParams{&paramsCount, &paramsGetInfo, &paramsGetValue, &paramsValueToText, &paramsTextToValue, &paramsFlush};
        static const clap_plugin_state_t kState{&stateSave, &stateLoad};
        static const clap_plugin_state_context_t kStateContext{&stateContextSave, &stateContextLoad};
        static const clap_plugin_latency_t kLatency{&latencyGet};
        static const clap_plugin_tail_t kTail{&tailGet};
        static const clap_plugin_render_t kRender{&renderHasHardRealtimeRequirement, &renderSet};
        static const clap_plugin_audio_ports_t kAudioPorts{&audioPortsCount, &audioPortsGet};
        static const clap_plugin_audio_ports_activation_t kAudioPortsActivation{&audioPortsCanActivateWhileProcessing,
                                                                                &audioPortsSetActive};
        static const clap_plugin_note_ports_t kNotePorts{&notePortsCount, &notePortsGet};
        static const clap_plugin_thread_pool_t kThreadPool{&threadPoolExec};
        static const clap_plugin_preset_load_t kPresetLoad{&presetLoadFromLocation};
        static const clap_plugin_remote_controls_t kRemoteControls{&remoteControlsCount, &remoteControlsGet};
        static const clap_plugin_timer_support_t kTimerSupport{&onTimer};
#if KEEL_HAS_UI
        static const clap_plugin_gui_t kGui{&guiIsApiSupported, &guiGetPreferredApi, &guiCreate,   &guiDestroy,
                                            &guiSetScale,       &guiGetSize,         &guiCanResize, &guiGetResizeHints,
                                            &guiAdjustSize,     &guiSetSize,         &guiSetParent, &guiSetTransient,
                                            &guiSuggestTitle,   &guiShow,            &guiHide};
        if (id != nullptr && std::strcmp(id, CLAP_EXT_GUI) == 0) {
            const Plugin& p = self(plugin);
            return p.definition_->createEditor != nullptr ? &kGui : nullptr;
        }
#endif
        if (id == nullptr) {
            return nullptr;
        }
        if (std::strcmp(id, CLAP_EXT_PARAMS) == 0) {
            return &kParams;
        }
        if (std::strcmp(id, CLAP_EXT_REMOTE_CONTROLS) == 0) {
            return self(plugin).definition_->spec->controllerPages.empty() ? nullptr : &kRemoteControls;
        }
        if (std::strcmp(id, CLAP_EXT_STATE) == 0) {
            return &kState;
        }
        if (std::strcmp(id, CLAP_EXT_STATE_CONTEXT) == 0) {
            return &kStateContext;
        }
        if (std::strcmp(id, CLAP_EXT_LATENCY) == 0) {
            return &kLatency;
        }
        if (std::strcmp(id, CLAP_EXT_TAIL) == 0) {
            return &kTail;
        }
        if (std::strcmp(id, CLAP_EXT_RENDER) == 0) {
            return &kRender;
        }
        if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) {
            return &kAudioPorts;
        }
        if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS_ACTIVATION) == 0 ||
            std::strcmp(id, CLAP_EXT_AUDIO_PORTS_ACTIVATION_COMPAT) == 0) {
            // Offered only when the product has a bus a host may switch off; with none, the
            // extension could answer nothing but false.
            const processor::Spec& spec = *self(plugin).definition_->spec;
            for (const processor::BusSpec& bus : spec.buses) {
                if (bus.optional) {
                    return &kAudioPortsActivation;
                }
            }
            return nullptr;
        }
        if (std::strcmp(id, CLAP_EXT_NOTE_PORTS) == 0) {
            return &kNotePorts;
        }
        if (std::strcmp(id, CLAP_EXT_THREAD_POOL) == 0) {
            return &kThreadPool;
        }
        if (std::strcmp(id, CLAP_EXT_PRESET_LOAD) == 0 || std::strcmp(id, CLAP_EXT_PRESET_LOAD_COMPAT) == 0) {
            return &kPresetLoad;
        }
        if (std::strcmp(id, CLAP_EXT_TIMER_SUPPORT) == 0) {
            // Offered only to a model with Control work of its own, the one thing its timer runs.
            return self(plugin).instance_->servicesControl() ? &kTimerSupport : nullptr;
        }
        return nullptr;
    }

    static constexpr std::uint32_t kNone = 0xFFFFFFFFu;

    /// The host's thread pool as an rt::WorkerSource (docs/MULTICORE.md §2): every level of a
    /// task set becomes one `request_exec`, the host calls exec(task) on its threads, each call
    /// runs inside a scope of its own so the guard, FTZ and the token are in place (RS-11). A
    /// level with more tasks than contexts runs on the audio thread.
    struct HostPool final : rt::WorkerSource {
        static constexpr std::uint32_t kMaxTasks = 32;
        Plugin* plugin = nullptr;
        std::atomic<rt::TaskSet*> set{nullptr};
        std::atomic<std::uint32_t> level{0};
        std::vector<std::unique_ptr<rt::RealtimeThreadContext>> contexts;

        /// The contexts, since a task runs as worker 1 + its index and a product sizes per-worker
        /// scratch by this count (it answered 1 until 2026-11-12, with worker indices up to 32).
        [[nodiscard]] std::uint32_t workerCount() const noexcept override {
            return plugin != nullptr && plugin->hostThreadPool_ != nullptr ? static_cast<std::uint32_t>(contexts.size()) : 0;
        }
        [[nodiscard]] bool realtimeReady() const noexcept override { return true; } // the host's audio-grade threads
        bool dispatch(rt::TaskSet& tasks, rt::Realtime& rt) noexcept override {
            const clap_host_thread_pool_t* host = plugin->hostThreadPool_;
            for (std::uint32_t l = 0; l < tasks.levelCount(); ++l) {
                const std::uint32_t count = tasks.levelSize(l);
                bool ran = false;
                if (count <= contexts.size() && host != nullptr) {
                    set.store(&tasks, std::memory_order_release);
                    level.store(l, std::memory_order_release);
                    ran = host->request_exec(plugin->host_, count);
                    set.store(nullptr, std::memory_order_release);
                }
                if (!ran) {
                    for (std::uint32_t i = 0; i < count; ++i) {
                        tasks.runIndexed(l, i, 0, rt);
                    }
                }
                tasks.closeLevel(l);
            }
            return true;
        }
    };

    static void CLAP_ABI threadPoolExec(const clap_plugin_t* plugin, uint32_t taskIndex) {
        Plugin& p = self(plugin);
        rt::TaskSet* tasks = p.pool_.set.load(std::memory_order_acquire);
        if (tasks == nullptr || taskIndex >= p.pool_.contexts.size()) {
            return;
        }
        rt::RealtimeScope scope(*p.pool_.contexts[taskIndex]);
        tasks->runIndexed(p.pool_.level.load(std::memory_order_acquire), taskIndex, 1 + taskIndex, scope.token());
    }

    clap_plugin_t plugin_{};
    const Definition* definition_;
    const clap_host_t* host_;
    base::NonRealtime nrt_;
    Link link_;
    std::unique_ptr<processor::Instance> instance_;
    rt::RealtimeThreadContext context_;
    events::Stream eventsIn_;
    events::Stream eventsOut_;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> ids_; ///< (id hash, table index), sorted
    std::vector<processor::BusConfig> busConfigs_;
    /// Per Spec bus, whether the host left the port active (clap.audio-ports-activation); ports
    /// start active, and activation applies at the next activate() (ADR-0049 rule 1).
    std::vector<std::uint8_t> busActive_;
    std::vector<processor::InputBus> inputs_;
    std::vector<processor::OutputBus> outputs_;
    std::vector<std::byte> stateScratch_;
    events::Transport transport_{};
    bool hasTransport_ = false;
    double sampleRate_ = 48000.0;
    std::uint32_t maxFrames_ = 0;
    /// The single-precision block a host's 64-bit buffers are converted through, one contiguous run
    /// per channel of every port, and the pointers into it a bus is given.
    std::vector<float> narrowed_;
    std::vector<float*> narrowedChannels_;
    base::SamplePosition position_ = 0;
    std::uint64_t eventsDroppedSeen_ = 0;     ///< audio thread: the stream's drop count at the last report
    std::uint64_t automationDroppedSeen_ = 0; ///< audio thread: the automation inbox's, likewise
    std::uint64_t editsRefusedSeen_ = 0;      ///< audio thread: the edits the host's queue refused, likewise
    processor::RenderMode renderMode_ = processor::RenderMode::Realtime;     ///< main thread: the mode the host last set
    processor::RenderMode configuredMode_ = processor::RenderMode::Realtime; ///< the mode the model was configured with
    bool active_ = false;
    bool processing_ = false;
    bool latencyPending_ = false; ///< main thread: a latency change the host hears at the next activate()
    std::atomic<bool> serviceCallbackAsked_{false}; ///< one request_callback until onMainThread runs
    // What the host is owed (tellHost, deliverToHost): told on the main thread with the control mutex free.
    std::atomic<bool> initialised_{false};    ///< init() has looked up the host's extensions
    base::ThreadId mainThread_{};             ///< the thread that called init()
    std::atomic<std::uint32_t> owedRescan_{0}; ///< kRescanOwed with the ParameterRescan flags asked since
    std::atomic<bool> owedDirty_{false};
    std::atomic<std::uint64_t> owedResize_{0}; ///< kResizeOwed with the last editor size asked for
    std::atomic<bool> owedTail_{false};        ///< told by the next block: clap.tail's changed() is [audio-thread]
    bool delivering_ = false;                  ///< main thread: inside deliverToHost
    int ownLocks_ = 0;                         ///< main thread: OwnLock depth
    bool rescanRestartAsked_ = false;          ///< main thread: a restart asked for an owed CLAP_PARAM_RESCAN_ALL
    /// The control tick (Model::serviceControl): the host timer it runs on, when the host keeps timers;
    /// otherwise process() asks for it every controlTickFrames_ frames, one request at a time.
    const clap_host_timer_support_t* hostTimers_ = nullptr;
    clap_id controlTimer_ = CLAP_INVALID_ID; ///< main thread
    std::uint64_t controlTickFrames_ = 0;    ///< set at activate(); 0 when process() asks for no tick
    std::uint64_t framesSinceControl_ = 0;   ///< audio thread
    std::atomic<bool> controlCallbackAsked_{false};
    const clap_host_params_t* hostParams_ = nullptr;
    const clap_host_preset_load_t* hostPresetLoad_ = nullptr;
    const clap_host_latency_t* hostLatency_ = nullptr;
    const clap_host_tail_t* hostTail_ = nullptr;
    const clap_host_state_t* hostState_ = nullptr;
    const clap_host_thread_check_t* hostThreadCheck_ = nullptr;
    const clap_host_thread_pool_t* hostThreadPool_ = nullptr;
    HostPool pool_;
#if KEEL_HAS_UI
    /// How many allocations in a row the host is asked to correct before the editor stops asking. An
    /// allowed allocation, or another parent, restores the count: what bounds a host that answers
    /// every request with yet another size the policy would change.
    static constexpr int kEditorAsksInARow = 4;

    /// An allocation and the scale it was seen at.
    struct EditorAllocation {
        ui::PixelSize pixels;
        float scale = 0.0f;
    };

    /// Marks a call the editor's own window is making into the plug-in. An editor destroyed inside
    /// one is kept until the outermost returns (guiDestroy), since its window's code is on the stack.
    struct EditorCallback {
        explicit EditorCallback(Plugin& plugin) noexcept : plugin_(plugin) { ++plugin_.inEditorCallback_; }
        ~EditorCallback() {
            if (--plugin_.inEditorCallback_ == 0) {
                plugin_.retiredEditors_.clear();
            }
        }
        EditorCallback(const EditorCallback&) = delete;
        EditorCallback& operator=(const EditorCallback&) = delete;
        Plugin& plugin_;
    };

    const clap_host_gui_t* hostGui_ = nullptr;
    std::unique_ptr<Gui> gui_;
    float hostScale_ = 0.0f;           ///< the host's set_scale, used until the editor has a parent
    bool pendingEditorResize_ = false; ///< the size get_size gave was stale: ask on the next main-thread turn
    bool pendingEditorAsk_ = false;    ///< the host allocated a size the policy would change: ask likewise
    bool editorQuiet_ = false;         ///< inside a request made without it being anyone's choice
    bool negotiatingEditor_ = false;   ///< inside request_resize: nothing asks the host again from here
    bool editorSizedByHost_ = false;   ///< the host called set_size since the last request began
    int editorAsks_ = kEditorAsksInARow; ///< requests left for allocations the policy would change
    EditorAllocation editorAsked_;     ///< the last such allocation the host was asked to correct
    EditorAllocation editorFrameSeen_; ///< the host's frame as the last look found it
    int inEditorCallback_ = 0;         ///< depth of calls the editor's window is making into the plug-in
    std::vector<std::unique_ptr<Gui>> retiredEditors_; ///< destroyed inside such a call, gone after it
#endif
};

#if KEEL_HAS_UI
void Gui::onTick(ui::platform::Window&) {
    if (owner != nullptr) {
        owner->editorTicked();
    }
}

void Gui::onScaleChanged(ui::platform::Window&, float) {
    if (owner != nullptr) {
        owner->editorScaleChanged();
    }
}
#endif

} // namespace

void describe(Definition& definition) {
    const processor::Spec& spec = *definition.spec;
    definition.versionText = std::to_string(spec.version.major) + "." + std::to_string(spec.version.minor) + "." +
                             std::to_string(spec.version.patch);
    // The preset-discovery provider of the bundle (docs/PRESETS.md §3): one per plugin, named after it.
    definition.presetProviderId = std::string(spec.id) + ".presets";
    definition.presetProviderName = std::string(spec.name) + " presets";
    definition.presetDescriptor.clap_version = CLAP_VERSION_INIT;
    definition.presetDescriptor.id = definition.presetProviderId.c_str();
    definition.presetDescriptor.name = definition.presetProviderName.c_str();
    definition.presetDescriptor.vendor = spec.vendor;
    definition.features.clear();
    const auto add = [&](std::uint32_t category, const char* feature) {
        if ((spec.categories & category) != 0) {
            definition.features.push_back(feature);
        }
    };
    add(processor::CategoryInstrument, CLAP_PLUGIN_FEATURE_INSTRUMENT);
    add(processor::CategoryAudioEffect, CLAP_PLUGIN_FEATURE_AUDIO_EFFECT);
    add(processor::CategoryNoteEffect, CLAP_PLUGIN_FEATURE_NOTE_EFFECT);
    add(processor::CategoryAnalyzer, CLAP_PLUGIN_FEATURE_ANALYZER);
    add(processor::CategorySynthesizer, CLAP_PLUGIN_FEATURE_SYNTHESIZER);
    add(processor::CategorySampler, CLAP_PLUGIN_FEATURE_SAMPLER);
    add(processor::CategoryFilter, CLAP_PLUGIN_FEATURE_FILTER);
    add(processor::CategoryDistortion, CLAP_PLUGIN_FEATURE_DISTORTION);
    add(processor::CategoryDelay, CLAP_PLUGIN_FEATURE_DELAY);
    add(processor::CategoryReverb, CLAP_PLUGIN_FEATURE_REVERB);
    add(processor::CategoryUtility, CLAP_PLUGIN_FEATURE_UTILITY);
    add(processor::CategoryMixing, CLAP_PLUGIN_FEATURE_MIXING);
    add(processor::CategoryMastering, CLAP_PLUGIN_FEATURE_MASTERING);
    // Channel features from the main output bus's default layout.
    for (const processor::BusSpec& bus : spec.buses) {
        if (bus.direction == processor::BusDirection::Output && bus.kind == processor::BusKind::Main) {
            const audio::ChannelLayout layout = bus.defaultLayout();
            if (layout == audio::ChannelLayout::mono()) {
                definition.features.push_back(CLAP_PLUGIN_FEATURE_MONO);
            } else if (layout == audio::ChannelLayout::stereo()) {
                definition.features.push_back(CLAP_PLUGIN_FEATURE_STEREO);
            } else if (layout.channelCount() > 2) {
                definition.features.push_back(CLAP_PLUGIN_FEATURE_SURROUND);
            }
            break;
        }
    }
    definition.features.push_back(nullptr);
    clap_plugin_descriptor_t& d = definition.descriptor;
    d.clap_version = CLAP_VERSION_INIT;
    d.id = spec.id;
    d.name = spec.name;
    d.vendor = spec.vendor;
    d.url = spec.url;
    d.manual_url = "";
    d.support_url = "";
    d.version = definition.versionText.c_str();
    d.description = spec.description;
    d.features = definition.features.data();
}

const clap_plugin_t* createPlugin(const Definition& definition, const clap_host_t* host) {
    if (definition.spec == nullptr || definition.create == nullptr || host == nullptr || !processor::isValid(*definition.spec)) {
        return nullptr;
    }
    auto* plugin = new (std::nothrow) Plugin(definition, host);
    return plugin != nullptr ? plugin->clapPlugin() : nullptr;
}

processor::Instance* instanceOf(const clap_plugin_t* plugin) noexcept {
    if (!Plugin::owns(plugin)) {
        return nullptr;
    }
    return &Plugin::self(plugin).instance();
}

} // namespace keel::formats::clap
