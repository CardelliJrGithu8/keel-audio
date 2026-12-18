// The CLAP adapter against an in-process fake host: entry and factory, descriptor, the plugin
// lifecycle, processing with audio and events both ways, parameters (info, values, text, flush
// in both directions), state with contexts, latency, tail, render mode, ports, and realtime
// safety of process() under the guard.

#include <keel/examples/reference_chain.hpp>
#include <keel/formats/clap/plugin.hpp>
#if KEEL_HAS_UI
#include <keel/examples/reference_chain_editor.hpp>
#include <keel/ui/bind/binding.hpp>
#include <keel/ui/platform/window.hpp>
#include <windows.h>

#include "../../testing/host_frame.hpp"
#endif
#include <keel/processor/testing/gain_model.hpp>
#include <keel/processor/testing/sidechain_model.hpp>
#include <keel/base/file.hpp>
#include <keel/base/log.hpp>
#include <keel/base/path.hpp>
#include <keel/base/rt_guard.hpp>
#include <keel/rt/task_set.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>
#include <clap/ext/audio-ports-activation.h>
#include <clap/ext/preset-load.h>
#include <clap/ext/remote-controls.h>
#include <clap/ext/timer-support.h>
#include <clap/factory/preset-discovery.h>

#include <keel/processor/testing/control_tick_model.hpp>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <system_error>
#include <atomic>
#include <cstring>
#include <span>
#include <thread>
#include <string>
#include <string_view>
#include <vector>

using namespace keel;
using keel::processor::testing::ControlTickModel;
using keel::processor::testing::GainModel;
namespace fc = keel::formats::clap;

namespace {

/// A host with the extensions the adapter looks up, counting what the plugin asks of it.
struct FakeHost {
    clap_host_t host{};
    clap_host_params_t params{};
    clap_host_thread_pool_t threadPool{};
    bool offerThreadPool = false;
    std::atomic<int> execCalls{0};
    std::atomic<int> execRequests{0};
    const clap_plugin_t* poolPlugin = nullptr; ///< the plugin whose exec the pool calls
    clap_host_state_t state{};
    clap_host_latency_t latency{};
    clap_host_tail_t tail{};
    clap_host_thread_check_t threadCheck{};
    clap_host_preset_load_t presetLoad{};
    clap_host_remote_controls_t remoteControls{};
    bool offerRemoteControls = false;
    clap_host_gui_t gui{};
    bool offerGui = false;
    clap_host_timer_support_t timers{};
    bool offerTimers = true;
    std::vector<std::pair<clap_id, uint32_t>> timerList; ///< the timers registered now: (id, period in ms)
    clap_id nextTimer = 7;
    int timerUnregisters = 0;
    bool acceptResize = true;
    int resizeRequests = 0;
    uint32_t requestedWidth = 0;
    uint32_t requestedHeight = 0;
#if KEEL_HAS_UI
    /// The host's own window around the editor, when a test gives it one: a host that says yes to a
    /// resize request sizes it, which is what its yes means.
    HWND frame = nullptr;
    /// With `frame`: the plug-in whose set_size the host then calls, as some hosts do and clap.gui
    /// does not require.
    const clap_plugin_t* sizedPlugin = nullptr;
    /// When not zero, the size the host grants whatever it was asked for.
    uint32_t grantWidth = 0;
    uint32_t grantHeight = 0;
    /// Run inside every resize request, before the answer.
    std::function<void()> insideResize;
#endif
    int remoteChanges = 0;
    int remoteSuggestions = 0;
    int mainThreadChecks = 0;
    int presetLoads = 0;
    int presetErrors = 0;
    std::string lastPresetLocation;
    int restarts = 0;
    int processRequests = 0;
    int callbacks = 0;
    int rescans = 0;
    int flushRequests = 0;
    int dirtyMarks = 0;
    int latencyChanges = 0;
    int tailChanges = 0;
    int tailChangesOnTheMainThread = 0;
    std::vector<clap_param_rescan_flags> rescanFlags; ///< every rescan's flags, in order
    /// Run inside rescan, mark_dirty and latency.changed, before they return: what a host that pumps
    /// its message loop there, or calls the plug-in back, does.
    std::function<void()> insideHostCall;
    bool mainThread = true;

    FakeHost() {
        host.clap_version = CLAP_VERSION_INIT;
        host.host_data = this;
        host.name = "Keel fake host";
        host.vendor = "Keel";
        host.url = "";
        host.version = "0";
        host.get_extension = &getExtension;
        host.request_restart = [](const clap_host_t* h) { ++self(h).restarts; };
        host.request_process = [](const clap_host_t* h) { ++self(h).processRequests; };
        host.request_callback = [](const clap_host_t* h) { ++self(h).callbacks; };
        params.rescan = [](const clap_host_t* h, clap_param_rescan_flags flags) {
            FakeHost& f = self(h);
            ++f.rescans;
            f.rescanFlags.push_back(flags);
            f.inside();
        };
        params.clear = [](const clap_host_t*, clap_id, clap_param_clear_flags) {};
        params.request_flush = [](const clap_host_t* h) { ++self(h).flushRequests; };
        state.mark_dirty = [](const clap_host_t* h) {
            ++self(h).dirtyMarks;
            self(h).inside();
        };
        latency.changed = [](const clap_host_t* h) {
            ++self(h).latencyChanges;
            self(h).inside();
        };
        tail.changed = [](const clap_host_t* h) {
            FakeHost& f = self(h);
            ++f.tailChanges;
            f.tailChangesOnTheMainThread += f.mainThread ? 1 : 0; // clap.tail: [audio-thread]
        };
        threadCheck.is_main_thread = [](const clap_host_t* h) { ++self(h).mainThreadChecks; return self(h).mainThread; };
        threadCheck.is_audio_thread = [](const clap_host_t* h) { return !self(h).mainThread; };
        remoteControls.changed = [](const clap_host_t* h) { ++self(h).remoteChanges; };
        remoteControls.suggest_page = [](const clap_host_t* h, clap_id) { ++self(h).remoteSuggestions; };
        gui.resize_hints_changed = [](const clap_host_t*) {};
        gui.request_resize = [](const clap_host_t* h, uint32_t width, uint32_t height) {
            FakeHost& f = self(h);
            ++f.resizeRequests;
            f.requestedWidth = width;
            f.requestedHeight = height;
#if KEEL_HAS_UI
            if (f.insideResize) {
                f.insideResize();
            }
            if (f.acceptResize && f.frame != nullptr) {
                const uint32_t grantedWidth = f.grantWidth != 0 ? f.grantWidth : width;
                const uint32_t grantedHeight = f.grantHeight != 0 ? f.grantHeight : height;
                static_cast<void>(keel::formats::testing::allocate(f.frame, static_cast<LONG>(grantedWidth), static_cast<LONG>(grantedHeight)));
                if (f.sizedPlugin != nullptr) {
                    const auto* pluginGui = static_cast<const clap_plugin_gui_t*>(f.sizedPlugin->get_extension(f.sizedPlugin, CLAP_EXT_GUI));
                    static_cast<void>(pluginGui->set_size(f.sizedPlugin, grantedWidth, grantedHeight));
                }
            }
#endif
            return f.acceptResize;
        };
        timers.register_timer = [](const clap_host_t* h, uint32_t period, clap_id* id) {
            FakeHost& f = self(h);
            *id = f.nextTimer++;
            f.timerList.emplace_back(*id, period);
            return true;
        };
        timers.unregister_timer = [](const clap_host_t* h, clap_id id) {
            FakeHost& f = self(h);
            ++f.timerUnregisters;
            std::erase_if(f.timerList, [id](const std::pair<clap_id, uint32_t>& t) { return t.first == id; });
            return true;
        };
        gui.request_show = [](const clap_host_t*) { return true; };
        gui.request_hide = [](const clap_host_t*) { return true; };
        gui.closed = [](const clap_host_t*, bool) {};
        presetLoad.on_error = [](const clap_host_t* h, uint32_t, const char* location, const char*, int32_t, const char*) {
            FakeHost& f = self(h);
            ++f.presetErrors;
            f.lastPresetLocation = location != nullptr ? location : "";
        };
        presetLoad.loaded = [](const clap_host_t* h, uint32_t, const char* location, const char*) {
            FakeHost& f = self(h);
            ++f.presetLoads;
            f.lastPresetLocation = location != nullptr ? location : "";
        };
        // A two-thread pool: request_exec runs exec(i) for every task on its own threads and
        // returns once they are done, as CLAP specifies.
        threadPool.request_exec = [](const clap_host_t* h, uint32_t tasks) -> bool {
            FakeHost& f = self(h);
            const clap_plugin_t* plugin = f.poolPlugin;
            const auto* ext = static_cast<const clap_plugin_thread_pool_t*>(plugin->get_extension(plugin, CLAP_EXT_THREAD_POOL));
            if (ext == nullptr) {
                return false;
            }
            ++f.execRequests;
            // A host's pool has its threads ready; this fake starts them per request, which
            // allocates on the calling audio thread, so the guard is told to allow it here.
            keel::base::guard::ScopedAllow allow;
            std::thread threads[2];
            for (int t = 0; t < 2; ++t) {
                threads[t] = std::thread([&f, plugin, ext, tasks, t]() {
                    for (uint32_t i = static_cast<uint32_t>(t); i < tasks; i += 2) {
                        ext->exec(plugin, i);
                        ++f.execCalls;
                    }
                });
            }
            threads[0].join();
            threads[1].join();
            return true;
        };
    }

    static FakeHost& self(const clap_host_t* h) { return *static_cast<FakeHost*>(h->host_data); }

    void inside() {
        if (insideHostCall) {
            insideHostCall();
        }
    }

    static const void* getExtension(const clap_host_t* h, const char* id) {
        FakeHost& f = self(h);
        if (std::strcmp(id, CLAP_EXT_PARAMS) == 0) {
            return &f.params;
        }
        if (std::strcmp(id, CLAP_EXT_REMOTE_CONTROLS) == 0 && f.offerRemoteControls) {
            return &f.remoteControls;
        }
        if (std::strcmp(id, CLAP_EXT_STATE) == 0) {
            return &f.state;
        }
        if (std::strcmp(id, CLAP_EXT_LATENCY) == 0) {
            return &f.latency;
        }
        if (std::strcmp(id, CLAP_EXT_TAIL) == 0) {
            return &f.tail;
        }
        if (std::strcmp(id, CLAP_EXT_THREAD_CHECK) == 0) {
            return &f.threadCheck;
        }
        if (std::strcmp(id, CLAP_EXT_THREAD_POOL) == 0 && f.offerThreadPool) {
            return &f.threadPool;
        }
        if (std::strcmp(id, CLAP_EXT_PRESET_LOAD) == 0) {
            return &f.presetLoad;
        }
        if (std::strcmp(id, CLAP_EXT_GUI) == 0 && f.offerGui) {
            return &f.gui;
        }
        if (std::strcmp(id, CLAP_EXT_TIMER_SUPPORT) == 0 && f.offerTimers) {
            return &f.timers;
        }
        return nullptr;
    }
};

/// Input events over a byte buffer of concrete event structs.
struct InputEvents {
    std::vector<const clap_event_header_t*> items;
    clap_input_events_t list{};

    InputEvents() {
        list.ctx = this;
        list.size = [](const clap_input_events_t* l) { return static_cast<uint32_t>(static_cast<InputEvents*>(l->ctx)->items.size()); };
        list.get = [](const clap_input_events_t* l, uint32_t i) -> const clap_event_header_t* {
            const auto& v = static_cast<InputEvents*>(l->ctx)->items;
            return i < v.size() ? v[i] : nullptr;
        };
    }
};

/// Output events copied into fixed storage (no allocation while the audio thread pushes).
struct OutputEvents {
    static constexpr std::size_t kBytes = 16384;
    alignas(8) unsigned char storage[kBytes];
    std::size_t used = 0;
    std::vector<const clap_event_header_t*> items; // reserved up front
    clap_output_events_t list{};

    OutputEvents() {
        items.reserve(256);
        list.ctx = this;
        list.try_push = [](const clap_output_events_t* l, const clap_event_header_t* event) {
            auto& o = *static_cast<OutputEvents*>(l->ctx);
            if (o.used + event->size > kBytes || o.items.size() == o.items.capacity()) {
                return false;
            }
            std::memcpy(o.storage + o.used, event, event->size);
            o.items.push_back(reinterpret_cast<const clap_event_header_t*>(o.storage + o.used));
            o.used += (event->size + 7) & ~std::size_t{7};
            return true;
        };
    }
    void clear() {
        used = 0;
        items.clear();
    }
    template <class E>
    const E* at(std::size_t i) const {
        return reinterpret_cast<const E*>(items[i]);
    }
};

struct ByteStream {
    std::vector<unsigned char> bytes;
    std::size_t readPosition = 0;
    clap_ostream_t out{};
    clap_istream_t in{};
    /// Run inside every read and write: a host whose stream waits on its message loop, or on a file.
    std::function<void()> insideCall;

    ByteStream() {
        out.ctx = this;
        out.write = [](const clap_ostream_t* s, const void* buffer, uint64_t size) -> int64_t {
            if (static_cast<ByteStream*>(s->ctx)->insideCall) {
                static_cast<ByteStream*>(s->ctx)->insideCall();
            }
            auto& b = static_cast<ByteStream*>(s->ctx)->bytes;
            const auto* p = static_cast<const unsigned char*>(buffer);
            const uint64_t chunk = size > 5 ? 5 : size; // short writes, as hosts may do
            b.insert(b.end(), p, p + chunk);
            return static_cast<int64_t>(chunk);
        };
        in.ctx = this;
        in.read = [](const clap_istream_t* s, void* buffer, uint64_t size) -> int64_t {
            auto& self = *static_cast<ByteStream*>(s->ctx);
            if (self.insideCall) {
                self.insideCall();
            }
            const std::size_t remaining = self.bytes.size() - self.readPosition;
            const std::size_t chunk = static_cast<std::size_t>(size < 7 ? size : 7) < remaining ? static_cast<std::size_t>(size < 7 ? size : 7) : remaining;
            std::memcpy(buffer, self.bytes.data() + self.readPosition, chunk);
            self.readPosition += chunk;
            return static_cast<int64_t>(chunk);
        };
    }
};

template <class T>
const T* ext(const clap_plugin_t* plugin, const char* id) {
    return static_cast<const T*>(plugin->get_extension(plugin, id));
}

clap_id gainId() { return GainModel::kGainId.hash; }

class PagedGain : public GainModel {
public:
    static const processor::Spec& spec() {
        static constexpr processor::ControllerPage pages[] = {
            {42, "Performance", "Main", {kGainId, {}, kMuteId, {}, {}, {}, {}, params::kBypassId}},
            {7, "Output", "", {kGainId}},
        };
        static const processor::Spec spec = [] {
            auto result = GainModel::spec();
            result.controllerPages = pages;
            return result;
        }();
        return spec;
    }
};

template <class M = GainModel>
struct ModelRig {
    FakeHost host;
    const clap_plugin_t* plugin = nullptr;

    explicit ModelRig(const char* pluginId = M::spec().id, bool offerRemoteControls = false, bool offerTimers = true) {
        host.offerRemoteControls = offerRemoteControls;
        host.offerTimers = offerTimers;
        // Calls are made unconditionally: KEEL_ASSERT compiles to nothing in Release builds.
        const clap_plugin_entry_t entry = fc::entryFor<M>();
        const bool initialised = entry.init("test");
        KEEL_ASSERT(initialised);
        static_cast<void>(initialised);
        const auto* factory = static_cast<const clap_plugin_factory_t*>(entry.get_factory(CLAP_PLUGIN_FACTORY_ID));
        plugin = factory->create_plugin(factory, &host.host, pluginId);
        if (plugin != nullptr && !plugin->init(plugin)) {
            plugin->destroy(plugin);
            plugin = nullptr;
        }
    }
    ~ModelRig() {
        if (plugin != nullptr) {
            plugin->destroy(plugin);
        }
    }
};

using Rig = ModelRig<>;

/// Stereo buffers for one block.
struct Buffers {
    static constexpr uint32_t kFrames = 64;
    float inL[kFrames], inR[kFrames], outL[kFrames], outR[kFrames];
    float* inPtr[2] = {inL, inR};
    float* outPtr[2] = {outL, outR};
    clap_audio_buffer_t in{};
    clap_audio_buffer_t out{};

    Buffers() {
        for (uint32_t f = 0; f < kFrames; ++f) {
            inL[f] = 0.001f * static_cast<float>(f);
            inR[f] = 0.5f;
            outL[f] = outR[f] = -9.0f;
        }
        in.data32 = inPtr;
        in.channel_count = 2;
        out.data32 = outPtr;
        out.channel_count = 2;
    }
};

/// The doubles a host running a 64-bit chain hands out. CLAP lets it choose per port, so the two
/// ports are separate: either may be float while the other is double.
struct WideBuffers {
    static constexpr uint32_t kFrames = Buffers::kFrames;
    double inL[kFrames], inR[kFrames], outL[kFrames], outR[kFrames];
    double* inPtr[2] = {inL, inR};
    double* outPtr[2] = {outL, outR};
    clap_audio_buffer_t in{};
    clap_audio_buffer_t out{};

    WideBuffers() {
        for (uint32_t f = 0; f < kFrames; ++f) {
            // The float value Buffers holds, widened: the comparison between the two paths is only
            // about the conversion, so the two must start from the same number.
            inL[f] = static_cast<double>(0.001f * static_cast<float>(f));
            inR[f] = 0.5;
            outL[f] = outR[f] = -9.0; // what the host left here last block
        }
        in.data64 = inPtr;
        in.channel_count = 2;
        out.data64 = outPtr;
        out.channel_count = 2;
    }
};

} // namespace

KEEL_TEST(clap_static_controller_pages) {
    Rig plain;
    KEEL_REQUIRE(plain.plugin != nullptr);
    KEEL_CHECK(plain.plugin->get_extension(plain.plugin, CLAP_EXT_REMOTE_CONTROLS) == nullptr);
    ModelRig<PagedGain> rig; // The host offers no remote-controls extension: enumeration still works.
    const auto* plugin = rig.plugin;
    KEEL_REQUIRE(plugin != nullptr);
    const auto* remote = ext<clap_plugin_remote_controls_t>(plugin, CLAP_EXT_REMOTE_CONTROLS);
    KEEL_REQUIRE(remote != nullptr);
    KEEL_CHECK_EQ(remote->count(plugin), 2u);
    const int checks = rig.host.mainThreadChecks;
    static_cast<void>(remote->count(plugin));
    static_cast<void>(remote->get(plugin, 0, nullptr));
    // Assertions are disabled in Release; both queries participate in the thread-check contract.
    KEEL_CHECK_EQ(rig.host.mainThreadChecks - checks, checks > 0 ? 2 : 0);
    KEEL_CHECK(plugin->get_extension(plugin, CLAP_EXT_REMOTE_CONTROLS_COMPAT) == nullptr);
    KEEL_CHECK_FALSE(remote->get(plugin, 0, nullptr));
    clap_remote_controls_page_t page{};
    page.page_id = 123;
    KEEL_CHECK_FALSE(remote->get(plugin, 2, &page));
    KEEL_CHECK_EQ(page.page_id, 123u);
    KEEL_CHECK_FALSE(remote->get(plugin, CLAP_INVALID_ID, &page));
    KEEL_REQUIRE(remote->get(plugin, 0, &page));
    KEEL_CHECK_EQ(page.page_id, 42u);
    KEEL_CHECK_EQ(std::string(page.page_name), std::string("Performance"));
    KEEL_CHECK_EQ(std::string(page.section_name), std::string("Main"));
    KEEL_CHECK_FALSE(page.is_for_preset);
    const clap_id expected[] = {gainId(), CLAP_INVALID_ID, GainModel::kMuteId.hash, CLAP_INVALID_ID,
                               CLAP_INVALID_ID, CLAP_INVALID_ID, CLAP_INVALID_ID, params::kBypassId.hash};
    const auto* parameters = ext<clap_plugin_params_t>(plugin, CLAP_EXT_PARAMS);
    for (std::uint32_t slot = 0; slot < CLAP_REMOTE_CONTROLS_COUNT; ++slot) {
        KEEL_CHECK_EQ(page.param_ids[slot], expected[slot]);
        if (page.param_ids[slot] != CLAP_INVALID_ID) {
            bool found = false;
            for (std::uint32_t index = 0; index < parameters->count(plugin); ++index) {
                clap_param_info_t info{};
                KEEL_REQUIRE(parameters->get_info(plugin, index, &info));
                found = found || info.id == page.param_ids[slot];
            }
            KEEL_CHECK(found);
        }
    }
    KEEL_REQUIRE(remote->get(plugin, 1, &page));
    KEEL_CHECK_EQ(page.page_id, 7u); // Explicit identity, not the enumeration index.
    KEEL_CHECK_EQ(page.param_ids[0], gainId());
    for (std::uint32_t slot = 1; slot < CLAP_REMOTE_CONTROLS_COUNT; ++slot) {
        KEEL_CHECK_EQ(page.param_ids[slot], CLAP_INVALID_ID);
    }
    ByteStream stream;
    const auto* state = ext<clap_plugin_state_context_t>(plugin, CLAP_EXT_STATE_CONTEXT);
    KEEL_REQUIRE(state->save(plugin, &stream.out, CLAP_STATE_CONTEXT_FOR_PRESET));
    KEEL_REQUIRE(state->load(plugin, &stream.in, CLAP_STATE_CONTEXT_FOR_PRESET));
    for (int cycle = 0; cycle < 3; ++cycle) {
        KEEL_REQUIRE(plugin->activate(plugin, 48000.0, 1, 64));
        KEEL_CHECK(plugin->get_extension(plugin, CLAP_EXT_REMOTE_CONTROLS) == remote);
        KEEL_CHECK_EQ(remote->count(plugin), 2u);
        KEEL_REQUIRE(remote->get(plugin, 0, &page));
        KEEL_CHECK_EQ(page.page_id, 42u);
        KEEL_CHECK_EQ(page.param_ids[0], gainId());
        plugin->deactivate(plugin);
    }
    ModelRig<PagedGain> supporting(PagedGain::spec().id, true);
    KEEL_REQUIRE(supporting.plugin != nullptr);
    const auto* supportingState = ext<clap_plugin_state_t>(supporting.plugin, CLAP_EXT_STATE);
    ByteStream saved;
    KEEL_REQUIRE(supportingState->save(supporting.plugin, &saved.out));
    KEEL_REQUIRE(supportingState->load(supporting.plugin, &saved.in));
    supporting.plugin->on_main_thread(supporting.plugin);
    KEEL_CHECK_EQ(supporting.host.remoteChanges, 0);
    KEEL_CHECK_EQ(supporting.host.remoteSuggestions, 0);
}

namespace {
/// A product's factory that tells its host things while the instance is being made.
std::unique_ptr<processor::Instance> makeGainTellingItsHost(const base::NonRealtime& nrt, processor::HostLink& host) {
    host.latencyChanged(64);
    host.tailChanged(0);
    host.stateDirty();
    host.requestParameterRescan(0);
    host.requestFlush();
    return fc::makeInstance<GainModel>(nrt, host);
}
} // namespace

KEEL_TEST(clap_what_a_product_tells_its_host_while_it_is_made_is_kept_and_reaches_no_host_yet) {
    // The adapter ran the product's factory in its initialiser list, before the members the host link
    // answers from existed (found on 2026-11-12, the twin of a fault Codex found in the VST3 adapter).
    // A latency reported then was wiped by its own member's initialiser, so the host never heard of
    // it; the other notifications read host pointers that were whatever the allocation held. Now:
    // nothing reaches the host from inside create_plugin, which clap forbids, and the latency is told
    // where clap allows it, inside the activate() that follows.
    const auto spec = GainModel::spec();
    fc::Definition definition;
    definition.spec = &spec;
    definition.create = &makeGainTellingItsHost;
    fc::describe(definition);
    FakeHost host;
    const clap_plugin_t* p = fc::createPlugin(definition, &host.host);
    KEEL_REQUIRE(p != nullptr);
    KEEL_CHECK_EQ(host.restarts, 0);
    KEEL_CHECK_EQ(host.callbacks, 0);
    KEEL_CHECK_EQ(host.rescans, 0);
    KEEL_CHECK_EQ(host.flushRequests, 0);
    KEEL_CHECK_EQ(host.dirtyMarks, 0);
    KEEL_CHECK_EQ(host.tailChanges, 0);
    KEEL_CHECK_EQ(host.latencyChanges, 0);
    KEEL_REQUIRE(p->init(p));
    KEEL_CHECK_EQ(host.latencyChanges, 0);
    KEEL_REQUIRE(p->activate(p, 48000.0, 1, Buffers::kFrames));
    KEEL_CHECK_EQ(host.latencyChanges, 1); // what the factory reported, told while being activated
    KEEL_CHECK_EQ(host.restarts, 0);
    p->deactivate(p);
    KEEL_REQUIRE(p->activate(p, 48000.0, 1, Buffers::kFrames));
    KEEL_CHECK_EQ(host.latencyChanges, 1); // once
    p->deactivate(p);
    p->destroy(p);
}

KEEL_TEST(clap_factory_rejects_invalid_controller_pages) {
    auto spec = PagedGain::spec();
    auto invalid = spec.controllerPages[0];
    invalid.parameters[0] = params::Id::of("missing.parameter");
    spec.controllerPages = {&invalid, 1};
    fc::Definition definition;
    definition.spec = &spec;
    definition.create = &fc::makeInstance<PagedGain>;
    fc::describe(definition);
    FakeHost host;
    const auto* plugin = fc::createPlugin(definition, &host.host);
    KEEL_CHECK(plugin == nullptr);
    if (plugin != nullptr) {
        plugin->destroy(plugin);
    }
}

KEEL_TEST(clap_entry_factory_descriptor_and_extensions) {
    const clap_plugin_entry_t entry = fc::entryFor<GainModel>();
    KEEL_CHECK(entry.clap_version.major == CLAP_VERSION_MAJOR);
    KEEL_CHECK(entry.init("some/path"));
    KEEL_CHECK(entry.get_factory("no.such.factory") == nullptr);
    const auto* factory = static_cast<const clap_plugin_factory_t*>(entry.get_factory(CLAP_PLUGIN_FACTORY_ID));
    KEEL_REQUIRE(factory != nullptr);
    KEEL_CHECK_EQ(factory->get_plugin_count(factory), 1u);
    const clap_plugin_descriptor_t* descriptor = factory->get_plugin_descriptor(factory, 0);
    KEEL_REQUIRE(descriptor != nullptr);
    KEEL_CHECK(std::strcmp(descriptor->id, GainModel::spec().id) == 0);
    KEEL_CHECK(std::strcmp(descriptor->name, "Keel Gain") == 0);
    KEEL_CHECK(std::strcmp(descriptor->version, "1.0.0") == 0);
    bool effect = false;
    bool stereo = false;
    for (const char* const* f = descriptor->features; *f != nullptr; ++f) {
        effect = effect || std::strcmp(*f, CLAP_PLUGIN_FEATURE_AUDIO_EFFECT) == 0;
        stereo = stereo || std::strcmp(*f, CLAP_PLUGIN_FEATURE_STEREO) == 0;
    }
    KEEL_CHECK(effect);
    KEEL_CHECK(stereo);
    KEEL_CHECK(factory->get_plugin_descriptor(factory, 1) == nullptr);

    FakeHost host;
    KEEL_CHECK(factory->create_plugin(factory, &host.host, "no.such.id") == nullptr);
    const clap_plugin_t* plugin = factory->create_plugin(factory, &host.host, descriptor->id);
    KEEL_REQUIRE(plugin != nullptr);
    KEEL_CHECK(plugin->desc == descriptor);
    KEEL_CHECK(plugin->init(plugin));
    KEEL_CHECK(plugin->get_extension(plugin, CLAP_EXT_PARAMS) != nullptr);
    KEEL_CHECK(plugin->get_extension(plugin, CLAP_EXT_STATE) != nullptr);
    KEEL_CHECK(plugin->get_extension(plugin, CLAP_EXT_STATE_CONTEXT) != nullptr);
    KEEL_CHECK(plugin->get_extension(plugin, CLAP_EXT_LATENCY) != nullptr);
    KEEL_CHECK(plugin->get_extension(plugin, CLAP_EXT_TAIL) != nullptr);
    KEEL_CHECK(plugin->get_extension(plugin, CLAP_EXT_RENDER) != nullptr);
    KEEL_CHECK(plugin->get_extension(plugin, CLAP_EXT_AUDIO_PORTS) != nullptr);
    KEEL_CHECK(plugin->get_extension(plugin, CLAP_EXT_NOTE_PORTS) != nullptr);
    KEEL_CHECK(plugin->get_extension(plugin, "clap.gui") == nullptr);
    KEEL_CHECK(fc::instanceOf(plugin) != nullptr);
    plugin->destroy(plugin);
    entry.deinit();
}

KEEL_TEST(clap_ports_describe_the_spec) {
    Rig rig;
    KEEL_REQUIRE(rig.plugin != nullptr);
    const auto* audio = ext<clap_plugin_audio_ports_t>(rig.plugin, CLAP_EXT_AUDIO_PORTS);
    KEEL_CHECK_EQ(audio->count(rig.plugin, true), 1u);
    KEEL_CHECK_EQ(audio->count(rig.plugin, false), 1u);
    clap_audio_port_info_t info{};
    KEEL_REQUIRE(audio->get(rig.plugin, 0, true, &info));
    KEEL_CHECK_EQ(info.channel_count, 2u);
    KEEL_CHECK(std::strcmp(info.port_type, CLAP_PORT_STEREO) == 0);
    KEEL_CHECK((info.flags & CLAP_AUDIO_PORT_IS_MAIN) != 0);
    KEEL_CHECK_EQ(info.in_place_pair, 0u); // the gain model processes in place
    KEEL_REQUIRE(audio->get(rig.plugin, 0, false, &info));
    KEEL_CHECK_EQ(info.in_place_pair, 0u);
    KEEL_CHECK(std::strcmp(info.name, "out") == 0);
    KEEL_CHECK_FALSE(audio->get(rig.plugin, 1, false, &info));

    const auto* notes = ext<clap_plugin_note_ports_t>(rig.plugin, CLAP_EXT_NOTE_PORTS);
    KEEL_CHECK_EQ(notes->count(rig.plugin, true), 1u);
    KEEL_CHECK_EQ(notes->count(rig.plugin, false), 1u);
    clap_note_port_info_t note{};
    KEEL_REQUIRE(notes->get(rig.plugin, 0, true, &note));
    KEEL_CHECK((note.supported_dialects & CLAP_NOTE_DIALECT_CLAP) != 0);
    KEEL_CHECK((note.supported_dialects & CLAP_NOTE_DIALECT_MIDI) != 0);
    KEEL_CHECK_EQ(note.preferred_dialect, static_cast<uint32_t>(CLAP_NOTE_DIALECT_CLAP));
    KEEL_CHECK(std::strcmp(note.name, "notes") == 0);
}

KEEL_TEST(clap_parameters_expose_the_table_with_stable_ids) {
    Rig rig;
    KEEL_REQUIRE(rig.plugin != nullptr);
    const auto* params = ext<clap_plugin_params_t>(rig.plugin, CLAP_EXT_PARAMS);
    KEEL_CHECK_EQ(params->count(rig.plugin), 3u); // gain, mute, and the framework bypass
    clap_param_info_t info{};
    KEEL_REQUIRE(params->get_info(rig.plugin, 0, &info));
    KEEL_CHECK_EQ(info.id, gainId());
    KEEL_CHECK(std::strcmp(info.name, "Gain") == 0);
    KEEL_CHECK(std::strcmp(info.module, "Gain") == 0);
    KEEL_CHECK((info.flags & CLAP_PARAM_IS_AUTOMATABLE) != 0);
    KEEL_CHECK((info.flags & CLAP_PARAM_IS_MODULATABLE) != 0);
    KEEL_CHECK((info.flags & CLAP_PARAM_IS_STEPPED) == 0);
    KEEL_CHECK_EQ(info.min_value, 0.0);
    KEEL_CHECK_EQ(info.max_value, 2.0);
    KEEL_CHECK_EQ(info.default_value, 1.0);
    KEEL_REQUIRE(params->get_info(rig.plugin, 1, &info)); // mute: boolean
    KEEL_CHECK((info.flags & CLAP_PARAM_IS_STEPPED) != 0);
    bool bypassSeen = false;
    for (uint32_t i = 0; i < params->count(rig.plugin); ++i) {
        KEEL_REQUIRE(params->get_info(rig.plugin, i, &info));
        bypassSeen = bypassSeen || (info.flags & CLAP_PARAM_IS_BYPASS) != 0;
    }
    KEEL_CHECK(bypassSeen);
    KEEL_CHECK_FALSE(params->get_info(rig.plugin, 99, &info));

    double value = 0.0;
    KEEL_REQUIRE(params->get_value(rig.plugin, gainId(), &value));
    KEEL_CHECK_EQ(value, 1.0);
    KEEL_CHECK_FALSE(params->get_value(rig.plugin, 12345u, &value));
    char text[64];
    KEEL_REQUIRE(params->value_to_text(rig.plugin, gainId(), 1.25, text, sizeof(text)));
    double parsed = 0.0;
    KEEL_REQUIRE(params->text_to_value(rig.plugin, gainId(), text, &parsed));
    KEEL_CHECK_NEAR(parsed, 1.25, 1e-3);
}

KEEL_TEST(clap_lifecycle_processing_and_events_both_ways) {
    Rig rig;
    KEEL_REQUIRE(rig.plugin != nullptr);
    const clap_plugin_t* p = rig.plugin;
    KEEL_CHECK_FALSE(p->start_processing(p)); // not active yet
    KEEL_REQUIRE(p->activate(p, 48000.0, 1, Buffers::kFrames));
    KEEL_CHECK_FALSE(p->activate(p, 48000.0, 1, Buffers::kFrames)); // already active
    KEEL_CHECK_EQ(ext<clap_plugin_latency_t>(p, CLAP_EXT_LATENCY)->get(p), 0u);
    KEEL_CHECK_EQ(ext<clap_plugin_tail_t>(p, CLAP_EXT_TAIL)->get(p), 0u);
    KEEL_REQUIRE(p->start_processing(p));

    Buffers buffers;
    InputEvents in;
    OutputEvents out;
    clap_event_param_value_t gain{};
    gain.header.size = sizeof(gain);
    gain.header.time = 0;
    gain.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
    gain.header.type = CLAP_EVENT_PARAM_VALUE;
    gain.param_id = gainId();
    gain.note_id = -1;
    gain.port_index = -1;
    gain.channel = -1;
    gain.key = -1;
    gain.value = 0.5;
    clap_event_note_t noteOn{};
    noteOn.header.size = sizeof(noteOn);
    noteOn.header.time = 10;
    noteOn.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
    noteOn.header.type = CLAP_EVENT_NOTE_ON;
    noteOn.note_id = 7;
    noteOn.port_index = 0;
    noteOn.channel = 0;
    noteOn.key = 60;
    noteOn.velocity = 0.8;
    clap_event_note_t noteOff = noteOn;
    noteOff.header.time = 20;
    noteOff.header.type = CLAP_EVENT_NOTE_OFF;
    noteOff.velocity = 0.5;
    clap_event_transport_t transport{};
    transport.header.size = sizeof(transport);
    transport.header.time = 0;
    transport.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
    transport.header.type = CLAP_EVENT_TRANSPORT;
    transport.flags = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE | CLAP_TRANSPORT_IS_PLAYING | CLAP_TRANSPORT_HAS_TIME_SIGNATURE;
    transport.tempo = 100.0;
    transport.song_pos_beats = 3 * CLAP_BEATTIME_FACTOR;
    transport.tsig_num = 3;
    transport.tsig_denom = 4;
    in.items = {&gain.header, &noteOn.header, &noteOff.header};

    clap_process_t process{};
    process.steady_time = 4096;
    process.frames_count = Buffers::kFrames;
    process.transport = &transport;
    process.audio_inputs = &buffers.in;
    process.audio_outputs = &buffers.out;
    process.audio_inputs_count = 1;
    process.audio_outputs_count = 1;
    process.in_events = &in.list;
    process.out_events = &out.list;

    rig.host.mainThread = false;
    clap_process_status status = CLAP_PROCESS_ERROR;
    keel::testing::RealtimeProbe::reset();
    {
        keel::testing::RealtimeProbe probe;
        status = p->process(p, &process);
    }
    KEEL_CHECK_EQ(keel::testing::RealtimeProbe::violations(), 0u);
    rig.host.mainThread = true;
    KEEL_CHECK_EQ(status, static_cast<clap_process_status>(CLAP_PROCESS_CONTINUE));
    KEEL_CHECK_NEAR(buffers.outL[40], 0.5f * buffers.inL[40], 1e-6f); // gain 0.5 from the host's event
    KEEL_CHECK_NEAR(buffers.outR[40], 0.25f, 1e-6f);
    KEEL_CHECK_EQ(buffers.out.constant_mask, 0u);
    // The note off produced a note end (the gain model emits one per note off).
    KEEL_REQUIRE_EQ(out.items.size(), 1u);
    const auto* end = out.at<clap_event_note_t>(0);
    KEEL_CHECK_EQ(end->header.type, static_cast<uint16_t>(CLAP_EVENT_NOTE_END));
    KEEL_CHECK_EQ(end->header.time, 20u);
    KEEL_CHECK_EQ(end->note_id, 7);
    KEEL_CHECK_EQ(end->key, static_cast<int16_t>(60));
    // Host values are visible to the main thread afterwards.
    double value = 0.0;
    const auto* params = ext<clap_plugin_params_t>(p, CLAP_EXT_PARAMS);
    KEEL_REQUIRE(params->get_value(p, gainId(), &value));
    KEEL_CHECK_NEAR(value, 0.5, 1e-6);
    // The instance saw the transport and the steady time.
    KEEL_CHECK(fc::instanceOf(p)->configuration().sampleRate == 48000.0);

    p->reset(p);
    p->stop_processing(p);
    p->deactivate(p);
    KEEL_CHECK_EQ(rig.host.restarts, 0);
}

// The gain model declares its ports an in_place_pair, so a host may hand it one buffer per channel for
// both directions. Bypass must still play the input as it arrived: until 2026-10-05 the instance read
// its dry signal after the model had written over it, so bypass replayed the effect (COLLISION and
// Beef Up Down Low, 2026-10-04). The adapter's own entry points, driven as such a host drives them.
KEEL_TEST(clap_a_host_processing_in_place_hears_the_dry_input_when_bypassed) {
    Rig rig;
    KEEL_REQUIRE(rig.plugin != nullptr);
    const clap_plugin_t* p = rig.plugin;
    KEEL_REQUIRE(p->activate(p, 48000.0, 1, Buffers::kFrames));
    KEEL_REQUIRE(p->start_processing(p));
    rig.host.mainThread = false;
    // The ramp is 480 frames at 48 kHz, 7.5 blocks of 64: from block 10 every frame is dry.
    std::uint32_t wrong = 0;
    for (int b = 0; b < 12; ++b) {
        Buffers buffers;
        buffers.out.data32 = buffers.inPtr; // one buffer per channel, both ways
        float arrived[2][Buffers::kFrames];
        for (uint32_t f = 0; f < Buffers::kFrames; ++f) {
            buffers.inL[f] += static_cast<float>(b) * 0.01f; // a different block each time
            buffers.inR[f] += static_cast<float>(b) * 0.01f;
            arrived[0][f] = buffers.inL[f];
            arrived[1][f] = buffers.inR[f];
        }
        InputEvents in;
        OutputEvents out;
        clap_event_param_value_t value{};
        value.header.size = sizeof(value);
        value.header.time = 0;
        value.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        value.header.type = CLAP_EVENT_PARAM_VALUE;
        value.note_id = -1;
        value.port_index = -1;
        value.channel = -1;
        value.key = -1;
        if (b == 0) {
            value.param_id = gainId();
            value.value = 0.5;
            in.items = {&value.header};
        } else if (b == 1) {
            value.param_id = params::kBypassId.hash;
            value.value = 1.0;
            in.items = {&value.header};
        }
        clap_process_t process{};
        process.steady_time = static_cast<int64_t>(b) * Buffers::kFrames;
        process.frames_count = Buffers::kFrames;
        process.audio_inputs = &buffers.in;
        process.audio_outputs = &buffers.out;
        process.audio_inputs_count = 1;
        process.audio_outputs_count = 1;
        process.in_events = &in.list;
        process.out_events = &out.list;
        KEEL_REQUIRE_EQ(p->process(p, &process), static_cast<clap_process_status>(CLAP_PROCESS_CONTINUE));
        for (uint32_t f = 0; f < Buffers::kFrames; ++f) {
            if (b == 0) { // processed, in place
                wrong += buffers.inL[f] == arrived[0][f] * 0.5f ? 0u : 1u;
                wrong += buffers.inR[f] == arrived[1][f] * 0.5f ? 0u : 1u;
            } else if (b >= 10) { // the dry input, exactly
                wrong += buffers.inL[f] == arrived[0][f] ? 0u : 1u;
                wrong += buffers.inR[f] == arrived[1][f] ? 0u : 1u;
            }
        }
    }
    rig.host.mainThread = true;
    KEEL_CHECK_EQ(wrong, 0u);
    KEEL_CHECK(fc::instanceOf(p)->bypassed());
    p->stop_processing(p);
    p->deactivate(p);
}

namespace {

/// What reaches the base log while a test holds it (base::setLogSink); the default comes back after.
struct CapturedLog {
    std::vector<std::string> lines;
    CapturedLog() { base::setLogSink(&CapturedLog::sink, this); }
    ~CapturedLog() { base::setLogSink(nullptr, nullptr); }
    CapturedLog(const CapturedLog&) = delete;
    CapturedLog& operator=(const CapturedLog&) = delete;
    static void sink(base::LogLevel, std::string_view message, void* context) noexcept {
        static_cast<CapturedLog*>(context)->lines.emplace_back(message);
    }
    [[nodiscard]] std::size_t count(std::string_view text) const {
        std::size_t n = 0;
        for (const std::string& line : lines) {
            n += line.find(text) != std::string::npos ? 1u : 0u;
        }
        return n;
    }
};

} // namespace

// A host that flooded a block lost events without a trace: the adapter discarded push()'s result, and
// nothing ever drained a plug-in's realtime log (backlog, 2026-09-27). A block's drops are now one realtime
// log line, written to the log on the main thread; the note off at the end of the flood still reaches the
// model, as events::Stream's release rule promises (ADR-0006).
KEEL_TEST(clap_a_block_that_brings_more_events_than_the_stream_holds_is_reported) {
    Rig rig;
    KEEL_REQUIRE(rig.plugin != nullptr);
    const clap_plugin_t* p = rig.plugin;
    KEEL_REQUIRE(p->activate(p, 48000.0, 1, Buffers::kFrames));
    KEEL_REQUIRE(p->start_processing(p));
    Buffers buffers;
    OutputEvents out;
    InputEvents in;
    constexpr std::size_t kNotes = 1100; // the stream holds 1024
    std::vector<clap_event_note_t> notes(kNotes + 1);
    for (std::size_t i = 0; i <= kNotes; ++i) {
        clap_event_note_t& n = notes[i];
        n.header.size = sizeof(n);
        n.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        n.header.type = static_cast<uint16_t>(i < kNotes ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF); // a note off last
        n.header.time = static_cast<uint32_t>(i * (Buffers::kFrames - 1) / kNotes); // in host time order
        n.note_id = i < kNotes ? static_cast<int32_t>(i) : 5;
        n.port_index = 0;
        n.channel = 0;
        n.key = static_cast<int16_t>(24 + (i < kNotes ? i : 5) % 72);
        n.velocity = 0.8;
        in.items.push_back(&n.header);
    }
    clap_process_t process{};
    process.steady_time = 0;
    process.frames_count = Buffers::kFrames;
    process.audio_inputs = &buffers.in;
    process.audio_outputs = &buffers.out;
    process.audio_inputs_count = 1;
    process.audio_outputs_count = 1;
    process.in_events = &in.list;
    process.out_events = &out.list;
    const std::string_view line = "more host events than the event stream holds";

    CapturedLog log;
    rig.host.mainThread = false;
    KEEL_CHECK_EQ(p->process(p, &process), static_cast<clap_process_status>(CLAP_PROCESS_CONTINUE));
    rig.host.mainThread = true;
    bool ended = false; // the model answers each note off with a note end
    for (std::size_t i = 0; i < out.items.size(); ++i) {
        const auto* e = out.at<clap_event_note_t>(i);
        ended = ended || (e->header.type == CLAP_EVENT_NOTE_END && e->note_id == 5);
    }
    KEEL_CHECK(ended);
    KEEL_CHECK_EQ(log.count(line), 0u); // nothing is formatted on the audio thread
    p->on_main_thread(p);
    for (const std::string& written : log.lines) {
        std::printf("    %s\n", written.c_str());
    }
    KEEL_CHECK_EQ(log.count(line), 1u);

    // A block the stream can hold says nothing more.
    in.items.resize(3);
    out.clear();
    rig.host.mainThread = false;
    KEEL_CHECK_EQ(p->process(p, &process), static_cast<clap_process_status>(CLAP_PROCESS_CONTINUE));
    rig.host.mainThread = true;
    p->on_main_thread(p);
    KEEL_CHECK_EQ(log.count(line), 1u);
    p->stop_processing(p);
    p->deactivate(p);
}

namespace {

/// The gain model, recording the block's transport and the Transport events of its stream.
struct TransportRecorder : GainModel {
    static inline bool hadBlockTransport = false;
    static inline events::Transport block{};
    static inline int streamEvents = 0;
    static inline std::uint32_t eventFrame = 0;
    static inline events::Transport event{};

    static void clear() {
        hadBlockTransport = false;
        block = events::Transport{};
        streamEvents = 0;
        eventFrame = 0;
        event = events::Transport{};
    }

    [[nodiscard]] processor::ProcessStatus process(processor::Block& b) noexcept {
        hadBlockTransport = b.transport != nullptr;
        if (b.transport != nullptr) {
            block = *b.transport;
        }
        if (b.eventsIn != nullptr) {
            for (const events::Event& e : *b.eventsIn) {
                if (e.kind == events::EventKind::Transport) {
                    ++streamEvents;
                    eventFrame = static_cast<std::uint32_t>(e.frame);
                    event = e.transport;
                }
            }
        }
        return GainModel::process(b);
    }
};

} // namespace

KEEL_TEST(clap_block_transport_is_the_transport_at_frame_zero) {
    // The host's process->transport says 100 bpm at beat 3 for sample 0; a transport event inside
    // the block changes the tempo to 140 at frame 20. Block::transport is the transport at frame 0
    // (events/transport.hpp), so the block keeps 100 bpm, beat 3 and the steady time as its sample
    // position, and the change reaches the model once, in the event stream at its frame. An event
    // at frame 0 is the block's transport. A block of no frames puts every event at frame 0 of the
    // stream, but an event whose own time is 20 is still not the block's transport: the adapter
    // tests the host's time, not the clamped frame.
    ModelRig<TransportRecorder> rig;
    KEEL_REQUIRE(rig.plugin != nullptr);
    const clap_plugin_t* p = rig.plugin;
    KEEL_REQUIRE(p->activate(p, 48000.0, 1, Buffers::kFrames));
    KEEL_REQUIRE(p->start_processing(p));
    Buffers buffers;
    OutputEvents out;
    clap_event_transport_t start{};
    start.header.size = sizeof(start);
    start.header.time = 0;
    start.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
    start.header.type = CLAP_EVENT_TRANSPORT;
    start.flags = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE | CLAP_TRANSPORT_IS_PLAYING;
    start.tempo = 100.0;
    start.song_pos_beats = 3 * CLAP_BEATTIME_FACTOR;
    clap_event_transport_t change = start;
    change.tempo = 140.0;
    const auto beatsAt20 = static_cast<clap_beattime>((3.0 + 20.0 * 100.0 / (60.0 * 48000.0)) * static_cast<double>(CLAP_BEATTIME_FACTOR));

    struct Case {
        std::uint32_t at;
        std::uint32_t frames;
    };
    for (const Case c : {Case{20u, Buffers::kFrames}, Case{0u, Buffers::kFrames}, Case{20u, 0u}}) {
        const std::uint32_t at = c.at;
        change.header.time = at;
        // At frame 0 the event's song position is the block's, so what the block reports is the event's.
        change.song_pos_beats = at == 0u ? start.song_pos_beats : beatsAt20;
        InputEvents in;
        in.items = {&change.header};
        clap_process_t process{};
        process.steady_time = 4096;
        process.frames_count = c.frames;
        process.transport = &start;
        process.audio_inputs = &buffers.in;
        process.audio_outputs = &buffers.out;
        process.audio_inputs_count = 1;
        process.audio_outputs_count = 1;
        process.in_events = &in.list;
        process.out_events = &out.list;
        TransportRecorder::clear();
        rig.host.mainThread = false;
        const clap_process_status status = p->process(p, &process);
        rig.host.mainThread = true;
        std::printf("    event at %u, %u frames: block bpm %.3f ppq %.9f samplePosition %lld; %d stream event(s), frame %u bpm %.3f ppq %.9f\n",
                    at, c.frames, TransportRecorder::block.bpm, TransportRecorder::block.ppqPosition,
                    static_cast<long long>(TransportRecorder::block.samplePosition), TransportRecorder::streamEvents,
                    TransportRecorder::eventFrame, TransportRecorder::event.bpm, TransportRecorder::event.ppqPosition);
        KEEL_CHECK_EQ(status, static_cast<clap_process_status>(CLAP_PROCESS_CONTINUE));
        KEEL_REQUIRE(TransportRecorder::hadBlockTransport);
        KEEL_CHECK_EQ(TransportRecorder::streamEvents, 1);
        KEEL_CHECK_EQ(TransportRecorder::eventFrame, c.frames == 0u ? 0u : at); // a block of no frames clamps it to 0
        KEEL_CHECK_EQ(TransportRecorder::event.bpm, 140.0);
        if (at == 20u) {
            KEEL_CHECK_EQ(TransportRecorder::block.bpm, 100.0);
            KEEL_CHECK_EQ(TransportRecorder::block.ppqPosition, 3.0);
            KEEL_CHECK_EQ(TransportRecorder::block.samplePosition, base::SamplePosition{4096});
        } else {
            KEEL_CHECK_EQ(TransportRecorder::block.bpm, 140.0); // the event at frame 0 is the block's
            KEEL_CHECK_EQ(TransportRecorder::block.ppqPosition, TransportRecorder::event.ppqPosition);
            KEEL_CHECK_EQ(TransportRecorder::block.ppqPosition, 3.0);
            KEEL_CHECK_EQ(TransportRecorder::block.samplePosition, base::SamplePosition{4096});
        }
        if (c.at == 20u && c.frames != 0u) {
            KEEL_CHECK_EQ(TransportRecorder::event.samplePosition, base::SamplePosition{4116});
        }
    }
    p->stop_processing(p);
    p->deactivate(p);
}

// A host can have a seconds time line and no beats: CLAP sets the position then, and the quarter notes and
// the bar start are only meaningful with the beats time line. Without `hasMusicalPosition` a ppq of 0 cannot
// be told from the downbeat at the start of a song. Asked by Velocity Magnet 2026-09-27 (their K-2).
KEEL_TEST(clap_transport_says_whether_the_quarter_notes_and_the_bar_start_are_meaningful) {
    ModelRig<TransportRecorder> rig;
    KEEL_REQUIRE(rig.plugin != nullptr);
    const clap_plugin_t* p = rig.plugin;
    KEEL_REQUIRE(p->activate(p, 48000.0, 1, Buffers::kFrames));
    KEEL_REQUIRE(p->start_processing(p));
    Buffers buffers;
    OutputEvents out;

    struct Case {
        const char* name;
        std::uint32_t flags;
        bool position;
        bool musical;
    };
    const Case cases[] = {
        {"seconds only", CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_SECONDS_TIMELINE, true, false},
        {"beats only", CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE, true, true},
        {"both", CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE | CLAP_TRANSPORT_HAS_SECONDS_TIMELINE, true,
         true},
        {"neither", CLAP_TRANSPORT_HAS_TEMPO, false, false},
    };
    for (const Case& c : cases) {
        clap_event_transport_t transport{};
        transport.header.size = sizeof(transport);
        transport.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        transport.header.type = CLAP_EVENT_TRANSPORT;
        transport.flags = c.flags | CLAP_TRANSPORT_IS_PLAYING;
        transport.tempo = 120.0;
        transport.song_pos_beats = 6 * CLAP_BEATTIME_FACTOR;
        transport.bar_start = 4 * CLAP_BEATTIME_FACTOR;
        transport.song_pos_seconds = 3 * CLAP_SECTIME_FACTOR;
        InputEvents in;
        clap_process_t process{};
        process.steady_time = 0;
        process.frames_count = Buffers::kFrames;
        process.transport = &transport;
        process.audio_inputs = &buffers.in;
        process.audio_outputs = &buffers.out;
        process.audio_inputs_count = 1;
        process.audio_outputs_count = 1;
        process.in_events = &in.list;
        process.out_events = &out.list;
        TransportRecorder::clear();
        rig.host.mainThread = false;
        const clap_process_status status = p->process(p, &process);
        rig.host.mainThread = true;
        KEEL_CHECK_EQ(status, static_cast<clap_process_status>(CLAP_PROCESS_CONTINUE));
        KEEL_REQUIRE(TransportRecorder::hadBlockTransport);
        const events::Transport& got = TransportRecorder::block;
        std::printf("    %s: position %d, musical %d, bar %d, ppq %.3f, bar start %.3f\n", c.name, got.hasPosition ? 1 : 0,
                    got.hasMusicalPosition ? 1 : 0, got.hasBarPosition ? 1 : 0, got.ppqPosition, got.barStartPpq);
        KEEL_CHECK_EQ(got.hasPosition, c.position);
        KEEL_CHECK_EQ(got.hasMusicalPosition, c.musical);
        KEEL_CHECK_EQ(got.hasBarPosition, c.musical); // CLAP carries the bar start with the beats time line
        KEEL_CHECK_EQ(got.ppqPosition, c.musical ? 6.0 : 0.0);
        KEEL_CHECK_EQ(got.barStartPpq, c.musical ? 4.0 : 0.0);
    }
    p->stop_processing(p);
    p->deactivate(p);
}

// RS-11: the model runs with denormals flushed whatever the host's thread had set - in process()
// and in the parameter flush the host calls on the audio thread while active. The calling thread's
// mode is cleared first; otherwise "on inside" could be the host's doing and prove nothing. The
// flush half of this failed until 2026-09-23: that path ran the model under the host's mode, with
// no realtime scope at all (found while answering the Bad Memory session's question).
KEEL_TEST(clap_process_and_active_flush_run_with_denormals_flushed_whatever_the_host_left) {
    Rig rig;
    KEEL_REQUIRE(rig.plugin != nullptr);
    const clap_plugin_t* p = rig.plugin;
    KEEL_REQUIRE(p->activate(p, 48000.0, 1, Buffers::kFrames));
    KEEL_REQUIRE(p->start_processing(p));
    const GainModel* model = fc::instanceOf(p)->modelAs<GainModel>();
    KEEL_REQUIRE(model != nullptr);
    Buffers buffers;
    InputEvents in;
    OutputEvents out;
    clap_process_t process{};
    process.frames_count = Buffers::kFrames;
    process.audio_inputs = &buffers.in;
    process.audio_outputs = &buffers.out;
    process.audio_inputs_count = 1;
    process.audio_outputs_count = 1;
    process.in_events = &in.list;
    process.out_events = &out.list;
    rig.host.mainThread = false;
    {
        rt::DenormalsPreserved hostMode;
        KEEL_REQUIRE(!rt::DenormalGuard::isFlushEnabled());
        KEEL_CHECK_EQ(p->process(p, &process), static_cast<clap_process_status>(CLAP_PROCESS_CONTINUE));
        KEEL_CHECK_FALSE(rt::DenormalGuard::isFlushEnabled()); // the host's mode comes back
        ext<clap_plugin_params_t>(p, CLAP_EXT_PARAMS)->flush(p, &in.list, &out.list);
        KEEL_CHECK_FALSE(rt::DenormalGuard::isFlushEnabled());
    }
    rig.host.mainThread = true;
    KEEL_CHECK_EQ(model->blocks(), std::uint64_t{1});
    KEEL_CHECK_EQ(model->flushingBlocks(), std::uint64_t{1});
    KEEL_CHECK_EQ(model->flushes(), 1u);
    KEEL_CHECK_EQ(model->flushingFlushes(), 1u);
    p->stop_processing(p);
    p->deactivate(p);
}

KEEL_TEST(clap_flush_carries_edits_in_both_directions) {
    Rig rig;
    KEEL_REQUIRE(rig.plugin != nullptr);
    const clap_plugin_t* p = rig.plugin;
    const auto* params = ext<clap_plugin_params_t>(p, CLAP_EXT_PARAMS);
    KEEL_REQUIRE(p->activate(p, 48000.0, 1, 64));

    // Editor -> host: a gesture and a value drain into the flush's output as CLAP events, and the
    // state is marked dirty once.
    processor::Instance* instance = fc::instanceOf(p);
    KEEL_REQUIRE(instance != nullptr);
    const std::uint32_t gainIndex = instance->parameters().indexOf(GainModel::kGainId).value_or(0);
    instance->bridge().beginGesture(gainIndex);
    instance->bridge().set(gainIndex, 1.5f);
    instance->bridge().endGesture(gainIndex);
    KEEL_CHECK_EQ(rig.host.dirtyMarks, 1);
    InputEvents none;
    OutputEvents out;
    params->flush(p, &none.list, &out.list);
    KEEL_REQUIRE_EQ(out.items.size(), 3u);
    KEEL_CHECK_EQ(out.items[0]->type, static_cast<uint16_t>(CLAP_EVENT_PARAM_GESTURE_BEGIN));
    KEEL_CHECK_EQ(out.items[1]->type, static_cast<uint16_t>(CLAP_EVENT_PARAM_VALUE));
    KEEL_CHECK_EQ(out.at<clap_event_param_value_t>(1)->value, 1.5);
    KEEL_CHECK_EQ(out.at<clap_event_param_value_t>(1)->param_id, gainId());
    KEEL_CHECK_EQ(out.items[2]->type, static_cast<uint16_t>(CLAP_EVENT_PARAM_GESTURE_END));

    // Host -> plugin through flush while not processing.
    clap_event_param_value_t value{};
    value.header.size = sizeof(value);
    value.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
    value.header.type = CLAP_EVENT_PARAM_VALUE;
    value.param_id = gainId();
    value.note_id = -1;
    value.port_index = -1;
    value.channel = -1;
    value.key = -1;
    value.value = 0.75;
    InputEvents in;
    in.items = {&value.header};
    out.clear();
    params->flush(p, &in.list, &out.list);
    double current = 0.0;
    KEEL_REQUIRE(params->get_value(p, gainId(), &current));
    KEEL_CHECK_NEAR(current, 0.75, 1e-6);
    KEEL_CHECK_EQ(out.items.size(), 0u);
    p->deactivate(p);

    // Before activation the flush still forwards editor edits, and host values land in the store
    // without an echo (what the CLAP validator's param-set-events test asserts).
    Rig fresh;
    KEEL_REQUIRE(fresh.plugin != nullptr);
    fc::instanceOf(fresh.plugin)->bridge().set(gainIndex, 0.25f);
    out.clear();
    ext<clap_plugin_params_t>(fresh.plugin, CLAP_EXT_PARAMS)->flush(fresh.plugin, &none.list, &out.list);
    KEEL_CHECK_EQ(out.items.size(), 1u);
    out.clear();
    value.value = 1.25;
    ext<clap_plugin_params_t>(fresh.plugin, CLAP_EXT_PARAMS)->flush(fresh.plugin, &in.list, &out.list);
    KEEL_CHECK_EQ(out.items.size(), 0u);
    KEEL_REQUIRE(ext<clap_plugin_params_t>(fresh.plugin, CLAP_EXT_PARAMS)->get_value(fresh.plugin, gainId(), &current));
    KEEL_CHECK_NEAR(current, 1.25, 1e-6);
    KEEL_CHECK_EQ(fresh.host.dirtyMarks, 1); // only the editor edit dirtied the state
}

// Automation a host delivers through process(), through params.flush while active (the audio thread)
// and through params.flush while configured but inactive (the main thread) reaches Control when it
// polls: the instance publishes after each (ADR-0007, amended 2026-10-03). Before that date none of
// the three did, and only the flush before the first activation - which stores a host value on
// Control with setFromHost and notifies at once - reached a listener; that path is unchanged and
// checked last. The adapter's own entry points, driven as a host drives them; not a run in a DAW.
KEEL_TEST(clap_automation_in_process_and_in_a_configured_flush_reaches_control) {
    struct Heard final : params::Listener {
        std::vector<std::pair<std::uint32_t, float>> host;
        int other = 0;
        void parameterChanged(std::uint32_t param, float plain, params::EditSource source) override {
            if (source == params::EditSource::Host) {
                host.emplace_back(param, plain);
            } else {
                ++other;
            }
        }
    };
    const auto valueEvent = [](clap_id id, double value) {
        clap_event_param_value_t event{};
        event.header.size = sizeof(event);
        event.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        event.header.type = CLAP_EVENT_PARAM_VALUE;
        event.param_id = id;
        event.note_id = -1;
        event.port_index = -1;
        event.channel = -1;
        event.key = -1;
        event.value = value;
        return event;
    };
    Rig rig;
    KEEL_REQUIRE(rig.plugin != nullptr);
    const clap_plugin_t* p = rig.plugin;
    const auto* params = ext<clap_plugin_params_t>(p, CLAP_EXT_PARAMS);
    processor::Instance* instance = fc::instanceOf(p);
    KEEL_REQUIRE(instance != nullptr);
    const std::uint32_t gain = instance->parameters().indexOf(GainModel::kGainId).value_or(99);
    const std::uint32_t mute = instance->parameters().indexOf(GainModel::kMuteId).value_or(99);
    Heard heard;
    instance->bridge().addListener(&heard);
    const auto poll = [&] {
        base::LockGuard lock(instance->controlMutex()); // as on_main_thread and the editor's timer hold it
        return instance->bridge().poll();
    };
    KEEL_REQUIRE(p->activate(p, 48000.0, 1, Buffers::kFrames));
    KEEL_REQUIRE(p->start_processing(p));

    Buffers buffers;
    OutputEvents out;
    const clap_event_param_value_t toHalf = valueEvent(gainId(), 0.5);
    InputEvents inBlock;
    inBlock.items = {&toHalf.header};
    clap_process_t process{};
    process.frames_count = Buffers::kFrames;
    process.audio_inputs = &buffers.in;
    process.audio_outputs = &buffers.out;
    process.audio_inputs_count = 1;
    process.audio_outputs_count = 1;
    process.in_events = &inBlock.list;
    process.out_events = &out.list;
    rig.host.mainThread = false;
    KEEL_CHECK_EQ(p->process(p, &process), static_cast<clap_process_status>(CLAP_PROCESS_CONTINUE));
    rig.host.mainThread = true;
    const bool afterProcess = poll();

    const clap_event_param_value_t muteOn = valueEvent(GainModel::kMuteId.hash, 1.0);
    InputEvents inFlush;
    inFlush.items = {&muteOn.header};
    rig.host.mainThread = false;
    params->flush(p, &inFlush.list, &out.list); // active: the audio thread
    rig.host.mainThread = true;
    const bool afterActiveFlush = poll();
    p->stop_processing(p);
    p->deactivate(p);

    const clap_event_param_value_t toMore = valueEvent(gainId(), 1.25);
    InputEvents inIdle;
    inIdle.items = {&toMore.header};
    params->flush(p, &inIdle.list, &out.list); // configured, inactive: the main thread
    const bool afterIdleFlush = poll();
    std::printf("    process, an active flush, an inactive one: poll() %s, %s, %s; Control heard %zu host value(s), %d of any "
                "other source; %zu event(s) went back to the host\n",
                afterProcess ? "true" : "false", afterActiveFlush ? "true" : "false", afterIdleFlush ? "true" : "false",
                heard.host.size(), heard.other, out.items.size());
    KEEL_CHECK(afterProcess);
    KEEL_CHECK(afterActiveFlush);
    KEEL_CHECK(afterIdleFlush);
    KEEL_REQUIRE_EQ(heard.host.size(), std::size_t{3});
    KEEL_CHECK_EQ(heard.host[0].first, gain);
    KEEL_CHECK_EQ(heard.host[0].second, 0.5f);
    KEEL_CHECK_EQ(heard.host[1].first, mute);
    KEEL_CHECK_EQ(heard.host[1].second, 1.0f);
    KEEL_CHECK_EQ(heard.host[2].first, gain);
    KEEL_CHECK_EQ(heard.host[2].second, 1.25f);
    KEEL_CHECK_EQ(heard.other, 0);
    KEEL_CHECK_EQ(out.items.size(), 0u); // the host's own values are never sent back to it
    KEEL_CHECK_EQ(instance->bridge().pendingEdits(), 0u);
    KEEL_CHECK_EQ(rig.host.dirtyMarks, 0);
    instance->bridge().removeListener(&heard);

    // Never activated: the flush stores the host's value on Control, which notifies at once, with no
    // poll and no pipeline (unchanged).
    Rig fresh;
    KEEL_REQUIRE(fresh.plugin != nullptr);
    Heard early;
    fc::instanceOf(fresh.plugin)->bridge().addListener(&early);
    ext<clap_plugin_params_t>(fresh.plugin, CLAP_EXT_PARAMS)->flush(fresh.plugin, &inIdle.list, &out.list);
    KEEL_REQUIRE_EQ(early.host.size(), std::size_t{1});
    KEEL_CHECK_EQ(early.host[0].second, 1.25f);
    KEEL_CHECK_FALSE(fc::instanceOf(fresh.plugin)->values().hasNewSnapshot());
    fc::instanceOf(fresh.plugin)->bridge().removeListener(&early);
}

namespace {

/// One block of Buffers through `p` on the audio thread, its output events in `out`.
clap_process_status processBlock(ModelRig<ControlTickModel>& rig, Buffers& buffers, OutputEvents& out) {
    InputEvents none;
    clap_process_t process{};
    process.frames_count = Buffers::kFrames;
    process.audio_inputs = &buffers.in;
    process.audio_outputs = &buffers.out;
    process.audio_inputs_count = 1;
    process.audio_outputs_count = 1;
    process.in_events = &none.list;
    process.out_events = &out.list;
    out.clear();
    rig.host.mainThread = false;
    const clap_process_status status = rig.plugin->process(rig.plugin, &process);
    rig.host.mainThread = true;
    return status;
}

/// The value events among `out`, in order.
std::vector<double> valuesIn(const OutputEvents& out) {
    std::vector<double> values;
    for (std::size_t i = 0; i < out.items.size(); ++i) {
        if (out.items[i]->type == CLAP_EVENT_PARAM_VALUE) {
            values.push_back(out.at<clap_event_param_value_t>(i)->value);
        }
    }
    return values;
}

} // namespace

// A model's own Control work (Model::serviceControl): Virtual Theremin's camera moves its hands with no
// editor open (its KEEL_AUDIT.md §5.5, 2026-10-03). A host that keeps timers runs it on one of 33 ms,
// editor or none. A host that is not processing hears the edits because the plug-in asks for a flush:
// CLAP requires that of a plug-in that moves a parameter itself, and nothing in the adapter asked for one
// before.
KEEL_TEST(clap_a_models_control_work_runs_on_a_host_timer_and_its_edits_ask_for_a_flush) {
    ModelRig<ControlTickModel> rig;
    KEEL_REQUIRE(rig.plugin != nullptr);
    const clap_plugin_t* p = rig.plugin;
    KEEL_REQUIRE_EQ(rig.host.timerList.size(), 1u);
    KEEL_CHECK_EQ(rig.host.timerList[0].second, 33u);
    const clap_id timer = rig.host.timerList[0].first;
    const auto* timers = ext<clap_plugin_timer_support_t>(p, CLAP_EXT_TIMER_SUPPORT);
    KEEL_REQUIRE(timers != nullptr);
    ControlTickModel* model = fc::instanceOf(p)->modelAs<ControlTickModel>();
    KEEL_REQUIRE(model != nullptr);

    // Never activated: the timer moves the gain, and the host is asked for the flush that carries it.
    model->moveTo(1.5f);
    timers->on_timer(p, timer);
    KEEL_CHECK_EQ(model->ticks(), 1u);
    KEEL_CHECK_EQ(rig.host.flushRequests, 1);
    timers->on_timer(p, timer + 100); // a timer that is not ours runs nothing
    KEEL_CHECK_EQ(model->ticks(), 1u);
    InputEvents none;
    OutputEvents out;
    ext<clap_plugin_params_t>(p, CLAP_EXT_PARAMS)->flush(p, &none.list, &out.list);
    KEEL_REQUIRE_EQ(out.items.size(), 2u);
    KEEL_CHECK_EQ(out.items[0]->type, static_cast<uint16_t>(CLAP_EVENT_PARAM_GESTURE_BEGIN));
    KEEL_CHECK_EQ(out.items[1]->type, static_cast<uint16_t>(CLAP_EVENT_PARAM_VALUE));
    KEEL_CHECK_EQ(out.at<clap_event_param_value_t>(1)->param_id, gainId());
    KEEL_CHECK_EQ(out.at<clap_event_param_value_t>(1)->value, 1.5);

    // Processing: the next tick's value leaves with the next block, and that block plays it.
    KEEL_REQUIRE(p->activate(p, 48000.0, 1, Buffers::kFrames));
    KEEL_REQUIRE(p->start_processing(p));
    model->moveTo(0.5f);
    timers->on_timer(p, timer);
    KEEL_CHECK_EQ(model->ticks(), 2u);
    Buffers buffers;
    KEEL_CHECK_EQ(processBlock(rig, buffers, out), static_cast<clap_process_status>(CLAP_PROCESS_CONTINUE));
    const std::vector<double> sent = valuesIn(out);
    KEEL_REQUIRE_EQ(sent.size(), 1u);
    KEEL_CHECK_EQ(sent[0], 0.5);
    KEEL_CHECK_NEAR(buffers.outR[40], 0.25f, 1e-6f); // 0.5 in, at the gain the tick set
    p->stop_processing(p);
    p->deactivate(p);

    // The plug-in's destruction takes its timer with it.
    p->destroy(p);
    rig.plugin = nullptr;
    KEEL_CHECK_EQ(rig.host.timerUnregisters, 1);
    KEEL_CHECK(rig.host.timerList.empty());
}

// A host that keeps no timers: process() asks for a main-thread callback about every 33 ms of audio, one
// request at a time, and the callback runs the model's Control work. Only while the host processes, then.
KEEL_TEST(clap_without_host_timers_process_asks_for_the_control_tick_about_every_33_ms) {
    ModelRig<ControlTickModel> rig(ControlTickModel::spec().id, false, false);
    KEEL_REQUIRE(rig.plugin != nullptr);
    const clap_plugin_t* p = rig.plugin;
    KEEL_CHECK(rig.host.timerList.empty());
    ControlTickModel* model = fc::instanceOf(p)->modelAs<ControlTickModel>();
    KEEL_REQUIRE(model != nullptr);
    KEEL_REQUIRE(p->activate(p, 48000.0, 1, Buffers::kFrames));
    KEEL_REQUIRE(p->start_processing(p));
    Buffers buffers;
    OutputEvents out;
    const int before = rig.host.callbacks;
    int blocks = 0;
    while (rig.host.callbacks == before && blocks < 100) {
        static_cast<void>(processBlock(rig, buffers, out));
        ++blocks;
    }
    KEEL_CHECK_EQ(blocks, 25); // 33 ms at 48 kHz is 1584 frames: the 25th block of 64 reaches it
    for (int b = 0; b < 50; ++b) {
        static_cast<void>(processBlock(rig, buffers, out));
    }
    KEEL_CHECK_EQ(rig.host.callbacks, before + 1); // one request until the callback comes
    KEEL_CHECK_EQ(model->ticks(), 0u);

    model->moveTo(0.5f);
    p->on_main_thread(p);
    KEEL_CHECK_EQ(model->ticks(), 1u);
    // The frames kept counting while the request was outstanding, so the next block asks again at once,
    // and carries the tick's edit to the host.
    static_cast<void>(processBlock(rig, buffers, out));
    KEEL_CHECK_EQ(rig.host.callbacks, before + 2);
    const std::vector<double> sent = valuesIn(out);
    KEEL_REQUIRE_EQ(sent.size(), 1u);
    KEEL_CHECK_EQ(sent[0], 0.5);
    std::printf("    no host timers: the first tick was asked for after %d blocks of 64 at 48 kHz\n", blocks);
}

// A model without Control work of its own costs nothing: no timer, no timer extension, no callbacks.
KEEL_TEST(clap_a_model_without_control_work_registers_no_timer_and_asks_for_no_tick) {
    Rig timed;
    KEEL_REQUIRE(timed.plugin != nullptr);
    KEEL_CHECK(timed.host.timerList.empty());
    KEEL_CHECK(ext<clap_plugin_timer_support_t>(timed.plugin, CLAP_EXT_TIMER_SUPPORT) == nullptr);

    Rig untimed(GainModel::spec().id, false, false);
    KEEL_REQUIRE(untimed.plugin != nullptr);
    const clap_plugin_t* p = untimed.plugin;
    KEEL_REQUIRE(p->activate(p, 48000.0, 1, Buffers::kFrames));
    KEEL_REQUIRE(p->start_processing(p));
    Buffers buffers;
    InputEvents none;
    OutputEvents out;
    clap_process_t process{};
    process.frames_count = Buffers::kFrames;
    process.audio_inputs = &buffers.in;
    process.audio_outputs = &buffers.out;
    process.audio_inputs_count = 1;
    process.audio_outputs_count = 1;
    process.in_events = &none.list;
    process.out_events = &out.list;
    untimed.host.mainThread = false;
    for (int b = 0; b < 100; ++b) {
        out.clear();
        static_cast<void>(p->process(p, &process));
    }
    untimed.host.mainThread = true;
    KEEL_CHECK_EQ(untimed.host.callbacks, 0);
}

// ---- the control mutex and the host -----------------------------------------------------------------------
// The VST3 adapter called its host while it held Instance::controlMutex(), which is not recursive, and Live
// first ended and then hung with Cardelli's Synthesizer in it (KEEL SUPPORT 2026-12-07, fixed for VST3 by
// 3085f04e). The CLAP adapter had the same shape: params.rescan, state.mark_dirty, latency.changed and the
// state stream's read and write were called with the mutex held. A host that pumps its message loop inside
// any of them fires the plug-in's timer and its main-thread callback on the same thread, and both take the
// mutex. These hosts do exactly that.

namespace {

/// What a host that pumps its message loop inside a call does to `p`: its timer fires (when the plug-in
/// has one) and the main-thread callback it asked for runs, on this thread, inside the call. Counts the
/// calls that came with the control mutex held by this thread; a pump inside a pump does nothing more.
struct Pump {
    const clap_plugin_t* plugin = nullptr;
    clap_id timer = CLAP_INVALID_ID;
    int pumps = 0;
    int underTheLock = 0;
    int depth = 0;

    void operator()() {
        processor::Instance* instance = fc::instanceOf(plugin);
        underTheLock += instance->controlMutex().heldByThisThread() ? 1 : 0;
        if (depth > 0) {
            return;
        }
        ++depth;
        ++pumps;
        if (timer != CLAP_INVALID_ID) {
            ext<clap_plugin_timer_support_t>(plugin, CLAP_EXT_TIMER_SUPPORT)->on_timer(plugin, timer);
        }
        plugin->on_main_thread(plugin);
        --depth;
    }
};

} // namespace

KEEL_TEST(clap_a_host_that_pumps_inside_mark_dirty_is_never_called_under_the_control_mutex) {
    ModelRig<ControlTickModel> rig;
    KEEL_REQUIRE(rig.plugin != nullptr);
    const clap_plugin_t* p = rig.plugin;
    KEEL_REQUIRE_EQ(rig.host.timerList.size(), 1u);
    Pump pump{p, rig.host.timerList[0].first};
    rig.host.insideHostCall = [&pump] { pump(); };
    ControlTickModel* model = fc::instanceOf(p)->modelAs<ControlTickModel>();
    KEEL_REQUIRE(model != nullptr);

    // The model's own tick moves the gain, so the state turns dirty and the host hears it.
    model->moveTo(1.25f);
    ext<clap_plugin_timer_support_t>(p, CLAP_EXT_TIMER_SUPPORT)->on_timer(p, pump.timer);
    p->on_main_thread(p); // whatever the tick could not tell at once
    std::printf("    %d pump(s) inside host calls; %d call(s) under the control mutex; %d mark_dirty, %u model tick(s)\n", pump.pumps,
                pump.underTheLock, rig.host.dirtyMarks, model->ticks());
    KEEL_CHECK_EQ(rig.host.dirtyMarks, 1);
    KEEL_CHECK(pump.pumps >= 1);
    KEEL_CHECK_EQ(pump.underTheLock, 0);
    KEEL_CHECK(model->ticks() >= 2); // the pump's own tick ran, the mutex being free
}

KEEL_TEST(clap_a_host_whose_state_stream_and_rescan_pump_is_never_called_under_the_control_mutex) {
    ModelRig<ControlTickModel> rig;
    KEEL_REQUIRE(rig.plugin != nullptr);
    const clap_plugin_t* p = rig.plugin;
    KEEL_REQUIRE_EQ(rig.host.timerList.size(), 1u);
    Pump pump{p, rig.host.timerList[0].first};
    rig.host.insideHostCall = [&pump] { pump(); };
    const auto* state = ext<clap_plugin_state_t>(p, CLAP_EXT_STATE);
    const auto* context = ext<clap_plugin_state_context_t>(p, CLAP_EXT_STATE_CONTEXT);

    ByteStream stream;
    stream.insideCall = [&pump] { pump(); };
    KEEL_REQUIRE(state->save(p, &stream.out));
    KEEL_REQUIRE(state->load(p, &stream.in));
    ByteStream preset;
    preset.insideCall = [&pump] { pump(); };
    KEEL_REQUIRE(context->save(p, &preset.out, CLAP_STATE_CONTEXT_FOR_PRESET));
    KEEL_REQUIRE(context->load(p, &preset.in, CLAP_STATE_CONTEXT_FOR_PRESET));
    p->on_main_thread(p);
    std::printf("    %d pump(s) inside stream reads, writes and rescans; %d call(s) under the control mutex; %d rescan(s)\n",
                pump.pumps, pump.underTheLock, rig.host.rescans);
    KEEL_CHECK(pump.pumps >= 4);
    KEEL_CHECK_EQ(pump.underTheLock, 0);
    KEEL_CHECK_EQ(rig.host.rescans, 2); // one for each load
}

KEEL_TEST(clap_a_host_that_pumps_inside_a_preset_loads_rescan_is_never_called_under_the_control_mutex) {
    Rig rig;
    KEEL_REQUIRE(rig.plugin != nullptr);
    const clap_plugin_t* p = rig.plugin;
    Pump pump{p};
    rig.host.insideHostCall = [&pump] { pump(); };
    const std::string text = "{\"format\": \"keel-preset\", \"formatVersion\": 1, \"meta\": {\"name\": \"Half\"}, "
                             "\"modules\": {\"format\": \"keel-instance\", \"formatVersion\": 1, \"parameters\": {\"gain.gain\": 0.5}}}";
    std::error_code ec;
    const std::filesystem::path path =
        std::filesystem::temp_directory_path(ec) /
        ("keel-clap-pump-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".keelpreset");
    const std::string location = path.string();
    keel::base::NonRealtime nrt;
    KEEL_REQUIRE(keel::base::writeFile(nrt, location.c_str(), std::as_bytes(std::span<const char>(text.data(), text.size()))).ok());
    const auto* load = ext<clap_plugin_preset_load_t>(p, CLAP_EXT_PRESET_LOAD);
    KEEL_CHECK(load->from_location(p, CLAP_PRESET_DISCOVERY_LOCATION_FILE, location.c_str(), nullptr));
    std::filesystem::remove(path, ec);
    std::printf("    %d pump(s) inside a preset load's host calls; %d call(s) under the control mutex; %d rescan(s), %d mark_dirty\n",
                pump.pumps, pump.underTheLock, rig.host.rescans, rig.host.dirtyMarks);
    KEEL_CHECK_EQ(rig.host.presetLoads, 1);
    KEEL_CHECK_EQ(rig.host.rescans, 1);
    KEEL_CHECK(pump.pumps >= 1);
    KEEL_CHECK_EQ(pump.underTheLock, 0);
}

KEEL_TEST(clap_a_host_that_pumps_inside_latency_changed_is_never_called_under_the_control_mutex) {
    // The factory reports a latency, which the host hears inside the activate() that follows.
    const auto spec = GainModel::spec();
    fc::Definition definition;
    definition.spec = &spec;
    definition.create = &makeGainTellingItsHost;
    fc::describe(definition);
    FakeHost host;
    const clap_plugin_t* p = fc::createPlugin(definition, &host.host);
    KEEL_REQUIRE(p != nullptr);
    KEEL_REQUIRE(p->init(p));
    Pump pump{p};
    host.insideHostCall = [&pump] { pump(); };
    KEEL_CHECK(p->activate(p, 48000.0, 1, Buffers::kFrames));
    std::printf("    %d pump(s) inside latency.changed; %d call(s) under the control mutex\n", pump.pumps, pump.underTheLock);
    KEEL_CHECK_EQ(host.latencyChanges, 1);
    KEEL_CHECK(pump.pumps >= 1);
    KEEL_CHECK_EQ(pump.underTheLock, 0);
    p->deactivate(p);
    p->destroy(p);
}

// A tick that finds the control mutex held - by a host thread that is saving, say, against the clap rules,
// or by this thread further out - skips its locked work instead of waiting: the next tick does it.
KEEL_TEST(clap_the_ticks_skip_rather_than_wait_while_another_thread_holds_the_control_mutex) {
    ModelRig<ControlTickModel> rig;
    KEEL_REQUIRE(rig.plugin != nullptr);
    const clap_plugin_t* p = rig.plugin;
    KEEL_REQUIRE_EQ(rig.host.timerList.size(), 1u);
    const clap_id timer = rig.host.timerList[0].first;
    const auto* timers = ext<clap_plugin_timer_support_t>(p, CLAP_EXT_TIMER_SUPPORT);
    processor::Instance* instance = fc::instanceOf(p);
    ControlTickModel* model = instance->modelAs<ControlTickModel>();
    KEEL_REQUIRE(model != nullptr);

    std::atomic<bool> held{false};
    std::atomic<bool> release{false};
    std::thread holder([&] {
        base::LockGuard lock(instance->controlMutex());
        held.store(true);
        const auto start = std::chrono::steady_clock::now();
        while (!release.load() && std::chrono::steady_clock::now() - start < std::chrono::seconds(3)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    while (!held.load()) {
        std::this_thread::yield();
    }
    const auto start = std::chrono::steady_clock::now();
    timers->on_timer(p, timer);
    p->on_main_thread(p);
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    const std::uint32_t ticksWhileHeld = model->ticks();
    release.store(true);
    holder.join();
    timers->on_timer(p, timer);
    std::printf("    the ticks returned after %.1f ms while another thread held the mutex; %u model tick(s) then, %u after\n",
                took * 1000.0, ticksWhileHeld, model->ticks());
    KEEL_CHECK(took < 1.0);
    KEEL_CHECK_EQ(ticksWhileHeld, 0u);
    KEEL_CHECK_EQ(model->ticks(), 1u);
}

// What the adapter owes the host while the mutex is held reaches it once the mutex is free: the host is
// asked for a main-thread callback, and the callback tells it.
KEEL_TEST(clap_what_is_owed_under_the_control_mutex_reaches_the_host_once_it_is_free) {
    Rig rig;
    KEEL_REQUIRE(rig.plugin != nullptr);
    const clap_plugin_t* p = rig.plugin;
    processor::Instance* instance = fc::instanceOf(p);
    int dirtyUnderTheLock = 0;
    int rescansUnderTheLock = 0;
    const int callbacksBefore = rig.host.callbacks;
    {
        base::LockGuard lock(instance->controlMutex()); // as History::edit and a model's tick hold it
        instance->host().stateDirty();
        instance->host().requestParameterRescan(processor::RescanValues);
        dirtyUnderTheLock = rig.host.dirtyMarks;
        rescansUnderTheLock = rig.host.rescans;
    }
    const int callbacksAsked = rig.host.callbacks - callbacksBefore;
    KEEL_CHECK_EQ(dirtyUnderTheLock, 0);
    KEEL_CHECK_EQ(rescansUnderTheLock, 0);
    KEEL_CHECK_EQ(callbacksAsked, 1); // one request for both
    p->on_main_thread(p);
    KEEL_CHECK_EQ(rig.host.dirtyMarks, 1);
    KEEL_CHECK_EQ(rig.host.rescans, 1);
    p->on_main_thread(p);
    KEEL_CHECK_EQ(rig.host.dirtyMarks, 1); // told once
    KEEL_CHECK_EQ(rig.host.rescans, 1);
}

// processor::ParameterRescan asks a CLAP host for the narrowest rescan that covers it. Values alone are
// values alone: names, modules and text come from the table, which a load does not touch, and a host told
// they changed reads them all again. Ranges, flags and the table itself need CLAP_PARAM_RESCAN_ALL, which
// clap.params allows only while the plug-in is deactivated: an active plug-in asks for the restart first.
KEEL_TEST(clap_a_parameter_rescan_asks_the_host_for_the_narrowest_flags) {
    Rig rig;
    KEEL_REQUIRE(rig.plugin != nullptr);
    const clap_plugin_t* p = rig.plugin;
    processor::HostLink& link = fc::instanceOf(p)->host();
    const auto last = [&] { return rig.host.rescanFlags.empty() ? 0u : rig.host.rescanFlags.back(); };

    ByteStream stream;
    KEEL_REQUIRE(ext<clap_plugin_state_t>(p, CLAP_EXT_STATE)->save(p, &stream.out));
    KEEL_REQUIRE(ext<clap_plugin_state_t>(p, CLAP_EXT_STATE)->load(p, &stream.in));
    KEEL_CHECK_EQ(last(), static_cast<clap_param_rescan_flags>(CLAP_PARAM_RESCAN_VALUES)); // a state load
    link.requestParameterRescan(processor::RescanValues);
    KEEL_CHECK_EQ(last(), static_cast<clap_param_rescan_flags>(CLAP_PARAM_RESCAN_VALUES));
    link.requestParameterRescan(processor::RescanText);
    KEEL_CHECK_EQ(last(), static_cast<clap_param_rescan_flags>(CLAP_PARAM_RESCAN_TEXT | CLAP_PARAM_RESCAN_INFO));
    link.requestParameterRescan(processor::RescanValues | processor::RescanText);
    KEEL_CHECK_EQ(last(), static_cast<clap_param_rescan_flags>(CLAP_PARAM_RESCAN_VALUES | CLAP_PARAM_RESCAN_TEXT | CLAP_PARAM_RESCAN_INFO));
    link.requestParameterRescan(0); // no flag says nothing narrower: what was always asked
    KEEL_CHECK_EQ(last(), static_cast<clap_param_rescan_flags>(CLAP_PARAM_RESCAN_VALUES | CLAP_PARAM_RESCAN_TEXT));
    link.requestParameterRescan(processor::RescanAll); // deactivated: at once
    KEEL_CHECK_EQ(last(), static_cast<clap_param_rescan_flags>(CLAP_PARAM_RESCAN_ALL));

    // Active: a restart is asked for, and the rescan waits for the deactivation.
    KEEL_REQUIRE(p->activate(p, 48000.0, 1, Buffers::kFrames));
    const int rescans = rig.host.rescans;
    const int restarts = rig.host.restarts;
    link.requestParameterRescan(processor::RescanInfo);
    p->on_main_thread(p);
    KEEL_CHECK_EQ(rig.host.rescans, rescans);
    KEEL_CHECK_EQ(rig.host.restarts, restarts + 1);
    p->deactivate(p);
    KEEL_CHECK_EQ(rig.host.rescans, rescans + 1);
    KEEL_CHECK_EQ(last(), static_cast<clap_param_rescan_flags>(CLAP_PARAM_RESCAN_ALL));
    KEEL_CHECK_EQ(rig.host.restarts, restarts + 1);
}

// clap.tail's changed() is [audio-thread]: a tail the model reports on the main thread reaches the host
// from the next block.
KEEL_TEST(clap_a_tail_change_reaches_the_host_on_the_audio_thread) {
    Rig rig;
    KEEL_REQUIRE(rig.plugin != nullptr);
    const clap_plugin_t* p = rig.plugin;
    KEEL_REQUIRE(p->activate(p, 48000.0, 1, Buffers::kFrames));
    KEEL_REQUIRE(p->start_processing(p));
    fc::instanceOf(p)->host().tailChanged(4800);
    KEEL_CHECK_EQ(rig.host.tailChanges, 0);
    Buffers buffers;
    InputEvents none;
    OutputEvents out;
    clap_process_t process{};
    process.frames_count = Buffers::kFrames;
    process.audio_inputs = &buffers.in;
    process.audio_outputs = &buffers.out;
    process.audio_inputs_count = 1;
    process.audio_outputs_count = 1;
    process.in_events = &none.list;
    process.out_events = &out.list;
    rig.host.mainThread = false;
    static_cast<void>(p->process(p, &process));
    out.clear();
    static_cast<void>(p->process(p, &process));
    rig.host.mainThread = true;
    KEEL_CHECK_EQ(rig.host.tailChanges, 1);
    KEEL_CHECK_EQ(rig.host.tailChangesOnTheMainThread, 0);
    p->stop_processing(p);
    p->deactivate(p);
}

KEEL_TEST(clap_state_round_trips_with_contexts_and_short_streams) {
    Rig a;
    Rig b;
    KEEL_REQUIRE(a.plugin != nullptr && b.plugin != nullptr);
    const auto* state = ext<clap_plugin_state_t>(a.plugin, CLAP_EXT_STATE);
    const auto* context = ext<clap_plugin_state_context_t>(a.plugin, CLAP_EXT_STATE_CONTEXT);
    const auto* params = ext<clap_plugin_params_t>(a.plugin, CLAP_EXT_PARAMS);
    const std::uint32_t gainIndex = fc::instanceOf(a.plugin)->parameters().indexOf(GainModel::kGainId).value_or(0);
    fc::instanceOf(a.plugin)->bridge().set(gainIndex, 1.75f);

    ByteStream stream;
    KEEL_REQUIRE(state->save(a.plugin, &stream.out));
    KEEL_CHECK(stream.bytes.size() > 8);
    KEEL_CHECK(std::memcmp(stream.bytes.data(), "KLST", 4) == 0);
    KEEL_REQUIRE(state->load(b.plugin, &stream.in));
    double value = 0.0;
    KEEL_REQUIRE(params->get_value(b.plugin, gainId(), &value));
    KEEL_CHECK_NEAR(value, 1.75, 1e-6);
    KEEL_CHECK(b.host.rescans >= 1);

    ByteStream preset;
    fc::instanceOf(a.plugin)->bridge().set(gainIndex, 0.5f);
    KEEL_REQUIRE(context->save(a.plugin, &preset.out, CLAP_STATE_CONTEXT_FOR_PRESET));
    KEEL_REQUIRE(context->load(b.plugin, &preset.in, CLAP_STATE_CONTEXT_FOR_PRESET));
    KEEL_REQUIRE(params->get_value(b.plugin, gainId(), &value));
    KEEL_CHECK_NEAR(value, 0.5, 1e-6);

    ByteStream garbage;
    garbage.bytes = {1, 2, 3, 4, 5};
    KEEL_CHECK_FALSE(state->load(b.plugin, &garbage.in));
    KEEL_REQUIRE(params->get_value(b.plugin, gainId(), &value));
    KEEL_CHECK_NEAR(value, 0.5, 1e-6); // untouched
}

KEEL_TEST(clap_render_mode_applies_at_activation) {
    Rig rig;
    KEEL_REQUIRE(rig.plugin != nullptr);
    const clap_plugin_t* p = rig.plugin;
    const auto* render = ext<clap_plugin_render_t>(p, CLAP_EXT_RENDER);
    KEEL_CHECK_FALSE(render->has_hard_realtime_requirement(p));
    KEEL_CHECK(render->set(p, CLAP_RENDER_OFFLINE));
    KEEL_CHECK_FALSE(render->set(p, 7));
    KEEL_REQUIRE(p->activate(p, 44100.0, 16, 256));
    KEEL_CHECK(fc::instanceOf(p)->configuration().mode == processor::RenderMode::Offline);
    KEEL_CHECK_EQ(fc::instanceOf(p)->configuration().maxFrames, 256u);
    p->deactivate(p);
    KEEL_CHECK(render->set(p, CLAP_RENDER_REALTIME));
    KEEL_REQUIRE(p->activate(p, 44100.0, 16, 256));
    KEEL_CHECK(fc::instanceOf(p)->configuration().mode == processor::RenderMode::Realtime);
    // Destroying an active plugin deactivates it first (the rig's destructor calls destroy).
}

// A host that sets the render mode while the plug-in is active, a bounce begun or ended. UnReal
// Reverb found it (docs/CAPABILITY_BACKLOG.md): a model configured Offline may run heavy work inline,
// and until 2026-09-30 every block took the new mode at once while the model kept the old one. Now
// the blocks keep the mode the model was configured with, the host is asked to restart, and the
// reactivation configures the new mode.
KEEL_TEST(clap_a_render_mode_set_while_active_waits_for_the_restart_it_asks_for) {
    Rig rig;
    KEEL_REQUIRE(rig.plugin != nullptr);
    const clap_plugin_t* p = rig.plugin;
    const auto* render = ext<clap_plugin_render_t>(p, CLAP_EXT_RENDER);
    KEEL_REQUIRE(p->activate(p, 48000.0, 1, Buffers::kFrames));
    KEEL_REQUIRE(p->start_processing(p));
    const GainModel* model = fc::instanceOf(p)->modelAs<GainModel>();
    KEEL_REQUIRE(model != nullptr);
    Buffers buffers;
    InputEvents in;
    OutputEvents out;
    clap_process_t process{};
    process.frames_count = Buffers::kFrames;
    process.audio_inputs = &buffers.in;
    process.audio_outputs = &buffers.out;
    process.audio_inputs_count = 1;
    process.audio_outputs_count = 1;
    process.in_events = &in.list;
    process.out_events = &out.list;
    // One block on the audio thread; whether it said Offline.
    const auto offline = [&] {
        out.used = 0;
        out.items.clear();
        rig.host.mainThread = false;
        const clap_process_status status = p->process(p, &process);
        rig.host.mainThread = true;
        KEEL_CHECK_EQ(status, static_cast<clap_process_status>(CLAP_PROCESS_CONTINUE));
        return (model->lastFlags() & processor::FlagOffline) != 0u;
    };
    const auto restart = [&] {
        p->stop_processing(p);
        p->deactivate(p);
        KEEL_REQUIRE(p->activate(p, 48000.0, 1, Buffers::kFrames));
        KEEL_REQUIRE(p->start_processing(p));
    };
    KEEL_CHECK_FALSE(offline());
    const int restarts = rig.host.restarts;

    // Offline while active: accepted, a restart asked for, and the blocks still realtime.
    KEEL_CHECK(render->set(p, CLAP_RENDER_OFFLINE));
    KEEL_CHECK_EQ(rig.host.restarts, restarts + 1);
    KEEL_CHECK_FALSE(offline());
    KEEL_CHECK(fc::instanceOf(p)->configuration().mode == processor::RenderMode::Realtime);
    // Asked again, nothing more: a second request would not bring the restart sooner.
    KEEL_CHECK(render->set(p, CLAP_RENDER_OFFLINE));
    KEEL_CHECK_EQ(rig.host.restarts, restarts + 1);
    restart();
    KEEL_CHECK(fc::instanceOf(p)->configuration().mode == processor::RenderMode::Offline);
    KEEL_CHECK(offline());

    // The mode it already has asks for nothing; back to realtime waits for its own restart.
    KEEL_CHECK(render->set(p, CLAP_RENDER_OFFLINE));
    KEEL_CHECK_EQ(rig.host.restarts, restarts + 1);
    KEEL_CHECK(render->set(p, CLAP_RENDER_REALTIME));
    KEEL_CHECK_EQ(rig.host.restarts, restarts + 2);
    KEEL_CHECK(offline());
    restart();
    KEEL_CHECK(fc::instanceOf(p)->configuration().mode == processor::RenderMode::Realtime);
    KEEL_CHECK_FALSE(offline());
}

// A host deactivates and reactivates with nothing changed. The adapter ran Model::configure every
// time until 2026-09-24, and a model that keeps state in what configure() allocates lost it: Bad
// Memory's learned memory went to nothing (their D-045). A new block size still configures.
KEEL_TEST(clap_an_unchanged_reactivation_does_not_configure_the_model_again) {
    Rig rig;
    KEEL_REQUIRE(rig.plugin != nullptr);
    const clap_plugin_t* p = rig.plugin;
    KEEL_REQUIRE(p->activate(p, 48000.0, 1, Buffers::kFrames));
    const GainModel* model = fc::instanceOf(p)->modelAs<GainModel>();
    KEEL_REQUIRE(model != nullptr);
    KEEL_CHECK_EQ(model->configures(), 1u);
    const std::uint32_t resets = model->resets();
    p->deactivate(p);
    KEEL_REQUIRE(p->activate(p, 48000.0, 1, Buffers::kFrames));
    KEEL_CHECK_EQ(model->configures(), 1u);
    KEEL_CHECK_EQ(model->resets(), resets + 1); // what it was playing is cleared all the same
    p->deactivate(p);
    KEEL_REQUIRE(p->activate(p, 48000.0, 1, Buffers::kFrames * 2));
    KEEL_CHECK_EQ(model->configures(), 2u);
}

// A latency the model reports from process() (Spectral Scrambler's LIVE switch, automated with no
// editor open). The audio thread asks for one main-thread callback; the callback asks the host for a
// restart; and the host hears the new latency from inside the activate() that follows, the only place
// clap.latency allows latency.changed() - which this adapter used to call whenever it was told.
KEEL_TEST(clap_a_latency_reported_in_process_reaches_the_host_through_a_restart) {
    Rig rig;
    KEEL_REQUIRE(rig.plugin != nullptr);
    const clap_plugin_t* p = rig.plugin;
    KEEL_REQUIRE(p->activate(p, 48000.0, 1, Buffers::kFrames));
    KEEL_REQUIRE(p->start_processing(p));
    GainModel* model = fc::instanceOf(p)->modelAs<GainModel>();
    KEEL_REQUIRE(model != nullptr);
    Buffers buffers;
    InputEvents in;
    OutputEvents out;
    clap_process_t process{};
    process.frames_count = Buffers::kFrames;
    process.audio_inputs = &buffers.in;
    process.audio_outputs = &buffers.out;
    process.audio_inputs_count = 1;
    process.audio_outputs_count = 1;
    process.in_events = &in.list;
    process.out_events = &out.list;
    const int callbacks = rig.host.callbacks;
    model->changeLatencyInProcess(2048);
    rig.host.mainThread = false;
    for (int block = 0; block < 3; ++block) {
        out.used = 0;
        out.items.clear();
        KEEL_CHECK_EQ(p->process(p, &process), static_cast<clap_process_status>(CLAP_PROCESS_CONTINUE));
    }
    rig.host.mainThread = true;
    KEEL_CHECK_EQ(rig.host.callbacks - callbacks, 1); // one request, however many blocks until it comes
    KEEL_CHECK_EQ(rig.host.restarts, 0);
    KEEL_CHECK_EQ(rig.host.latencyChanges, 0);
    p->on_main_thread(p);
    KEEL_CHECK_EQ(rig.host.restarts, 1);
    KEEL_CHECK_EQ(rig.host.latencyChanges, 0); // not while active
    p->on_main_thread(p);
    KEEL_CHECK_EQ(rig.host.restarts, 1); // once

    // The restart the host was asked for.
    p->stop_processing(p);
    p->deactivate(p);
    KEEL_REQUIRE(p->activate(p, 48000.0, 1, Buffers::kFrames));
    KEEL_CHECK_EQ(rig.host.latencyChanges, 1); // while being activated
    KEEL_CHECK_EQ(ext<clap_plugin_latency_t>(p, CLAP_EXT_LATENCY)->get(p), 2048u);
    KEEL_CHECK_EQ(model->configures(), 2u); // configured for the new latency
    p->deactivate(p);
    KEEL_REQUIRE(p->activate(p, 48000.0, 1, Buffers::kFrames));
    KEEL_CHECK_EQ(rig.host.latencyChanges, 1); // told once
}

KEEL_TEST(clap_reference_chain_bundle_definition_is_complete) {
    // The same path the generated entry of the .clap bundle takes.
    const clap_plugin_entry_t entry = fc::entryFor<keel::examples::ReferenceChain>();
    KEEL_REQUIRE(entry.init(""));
    const auto* factory = static_cast<const clap_plugin_factory_t*>(entry.get_factory(CLAP_PLUGIN_FACTORY_ID));
    KEEL_REQUIRE(factory != nullptr);
    const clap_plugin_descriptor_t* descriptor = factory->get_plugin_descriptor(factory, 0);
    KEEL_REQUIRE(descriptor != nullptr);
    KEEL_CHECK(std::strcmp(descriptor->id, "org.keel.examples.reference-chain") == 0);
    bool instrument = false;
    for (const char* const* f = descriptor->features; *f != nullptr; ++f) {
        instrument = instrument || std::strcmp(*f, CLAP_PLUGIN_FEATURE_INSTRUMENT) == 0;
    }
    KEEL_CHECK(instrument);
    FakeHost host;
    const clap_plugin_t* p = factory->create_plugin(factory, &host.host, descriptor->id);
    KEEL_REQUIRE(p != nullptr);
    KEEL_REQUIRE(p->init(p));
    const auto* audio = ext<clap_plugin_audio_ports_t>(p, CLAP_EXT_AUDIO_PORTS);
    KEEL_CHECK_EQ(audio->count(p, true), 0u);
    KEEL_CHECK_EQ(audio->count(p, false), 1u);
    KEEL_CHECK_EQ(ext<clap_plugin_params_t>(p, CLAP_EXT_PARAMS)->count(p), 7u); // six parameters and the bypass
    KEEL_REQUIRE(p->activate(p, 48000.0, 1, 64));
    KEEL_REQUIRE(p->start_processing(p));
    Buffers buffers;
    InputEvents in;
    OutputEvents out;
    clap_process_t process{};
    process.steady_time = -1; // no steady time: the adapter counts
    process.frames_count = Buffers::kFrames;
    process.audio_outputs = &buffers.out;
    process.audio_outputs_count = 1;
    process.in_events = &in.list;
    process.out_events = &out.list;
    host.mainThread = false;
    for (int block = 0; block < 4; ++block) {
        KEEL_CHECK_EQ(p->process(p, &process), static_cast<clap_process_status>(CLAP_PROCESS_CONTINUE));
    }
    host.mainThread = true;
    float peak = 0.0f;
    for (uint32_t f = 0; f < Buffers::kFrames; ++f) {
        peak = peak < std::abs(buffers.outL[f]) ? std::abs(buffers.outL[f]) : peak;
    }
    KEEL_CHECK(peak > 0.1f); // the free-running oscillator is audible
    p->stop_processing(p);
    p->deactivate(p);
    p->destroy(p);
    entry.deinit();
}

#if KEEL_HAS_UI
KEEL_TEST(clap_gui_extension_hosts_the_editor) {
    // The bundle's entry registers the editor; the test does the same by hand.
    fc::Definition& definition = fc::definitionFor<keel::examples::ReferenceChain>();
    definition.createEditor = &ui::makeEditor<keel::examples::ReferenceChainEditor>;
    FakeHost host;
    const clap_plugin_t* plugin = fc::createPlugin(definition, &host.host);
    KEEL_REQUIRE(plugin != nullptr);
    KEEL_REQUIRE(plugin->init(plugin));
    const auto* gui = static_cast<const clap_plugin_gui_t*>(plugin->get_extension(plugin, CLAP_EXT_GUI));
    KEEL_REQUIRE(gui != nullptr);
    KEEL_CHECK(gui->is_api_supported(plugin, CLAP_WINDOW_API_WIN32, false));
    KEEL_CHECK(!gui->is_api_supported(plugin, CLAP_WINDOW_API_WIN32, true));
    KEEL_CHECK(!gui->is_api_supported(plugin, CLAP_WINDOW_API_COCOA, false));
    const char* api = nullptr;
    bool floating = true;
    KEEL_CHECK(gui->get_preferred_api(plugin, &api, &floating));
    KEEL_CHECK(api != nullptr && std::strcmp(api, CLAP_WINDOW_API_WIN32) == 0);
    KEEL_CHECK(!floating);
    uint32_t width = 0;
    uint32_t height = 0;
    KEEL_CHECK(!gui->get_size(plugin, &width, &height)); // nothing created yet
    KEEL_REQUIRE(gui->create(plugin, CLAP_WINDOW_API_WIN32, false));
    KEEL_CHECK(gui->get_size(plugin, &width, &height));
    KEEL_CHECK(width > 200u && height > 150u);
    // The chain's editor zooms between 0.75 and 2: resizable, with its proportions held.
    KEEL_CHECK(gui->can_resize(plugin));
    clap_gui_resize_hints_t hints{};
    KEEL_CHECK(gui->get_resize_hints(plugin, &hints));
    KEEL_CHECK(hints.can_resize_horizontally && hints.can_resize_vertically && hints.preserve_aspect_ratio);
    KEEL_CHECK(hints.aspect_ratio_width > 0u && hints.aspect_ratio_height > 0u);
    // Before there is a parent to ask, the host's scale answers the size question.
    KEEL_CHECK(gui->set_scale(plugin, 1.0));
    uint32_t oneWidth = 0;
    uint32_t oneHeight = 0;
    KEEL_CHECK(gui->get_size(plugin, &oneWidth, &oneHeight));
    KEEL_CHECK(gui->set_scale(plugin, 2.0));
    uint32_t twoWidth = 0;
    uint32_t twoHeight = 0;
    KEEL_CHECK(gui->get_size(plugin, &twoWidth, &twoHeight));
    KEEL_CHECK(twoWidth + 1u >= 2u * oneWidth && twoWidth <= 2u * oneWidth + 1u);
    KEEL_CHECK_FALSE(gui->set_scale(plugin, 0.0));
    KEEL_CHECK(gui->set_scale(plugin, 1.0));
    // adjust_size answers with the editor's proportions inside its zoom range, and gives one answer.
    uint32_t adjustedWidth = oneWidth * 3u / 2u;
    uint32_t adjustedHeight = oneHeight * 3u; // taller than the proportions allow
    KEEL_CHECK(gui->adjust_size(plugin, &adjustedWidth, &adjustedHeight));
    KEEL_CHECK_EQ(adjustedWidth, oneWidth * 3u / 2u);
    KEEL_CHECK(adjustedHeight + 2u >= oneHeight * 3u / 2u && adjustedHeight <= oneHeight * 3u / 2u + 2u);
    uint32_t againWidth = adjustedWidth;
    uint32_t againHeight = adjustedHeight;
    KEEL_CHECK(gui->adjust_size(plugin, &againWidth, &againHeight));
    KEEL_CHECK(againWidth == adjustedWidth && againHeight == adjustedHeight);
    uint32_t hugeWidth = 100000u;
    uint32_t hugeHeight = 100000u;
    KEEL_CHECK(gui->adjust_size(plugin, &hugeWidth, &hugeHeight));
    KEEL_CHECK(hugeWidth <= 2u * oneWidth + 1u); // the zoom stops at 2
    KEEL_CHECK(gui->set_size(plugin, adjustedWidth, adjustedHeight));
    KEEL_CHECK(gui->get_size(plugin, &width, &height));
    KEEL_CHECK(width == adjustedWidth && height == adjustedHeight);
    KEEL_CHECK_NEAR(fc::instanceOf(plugin)->editorState().zoom, 1.5f, 0.01f);

    // A hidden top-level window stands in for the host's editor frame.
    const HWND parent = CreateWindowExW(0, L"STATIC", L"host", WS_OVERLAPPEDWINDOW, 0, 0, 400, 300, nullptr, nullptr,
                                        GetModuleHandleW(nullptr), nullptr);
    KEEL_REQUIRE(parent != nullptr);
    clap_window_t window{};
    window.api = CLAP_WINDOW_API_WIN32;
    window.win32 = parent;
    KEEL_CHECK(gui->set_parent(plugin, &window));
    KEEL_CHECK(gui->get_size(plugin, &width, &height));
    KEEL_CHECK(gui->show(plugin));
    KEEL_CHECK(gui->hide(plugin));
    HWND child = GetWindow(parent, GW_CHILD);
    KEEL_CHECK(child != nullptr);
    clap_window_t bad{};
    bad.api = CLAP_WINDOW_API_COCOA;
    KEEL_CHECK(!gui->set_parent(plugin, &bad));
    gui->destroy(plugin);
    KEEL_CHECK(!gui->get_size(plugin, &width, &height));
    KEEL_CHECK(GetWindow(parent, GW_CHILD) == nullptr); // the embedded window went with the GUI
    DestroyWindow(parent);
    // Without an editor factory the extension is absent.
    definition.createEditor = nullptr;
    KEEL_CHECK(plugin->get_extension(plugin, CLAP_EXT_GUI) == nullptr);
    plugin->destroy(plugin);
}

namespace {

/// Runs this thread's message loop, as a host's main thread does, until `done` or `seconds` have
/// passed. Returns the seconds it ran.
double runMessageLoop(const std::function<bool()>& done, double seconds) {
    const auto start = std::chrono::steady_clock::now();
    const auto elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); };
    while (!done() && elapsed() < seconds) {
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE) != 0) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        Sleep(1);
    }
    return elapsed();
}

} // namespace

// An edit made in the editor reaches a host that is not processing: the editor's tick asks for a flush
// while edits wait (clap/ext/params.h, "Turning a knob on the Plugin interface"). Nothing asked before
// 2026-10-03, so a knob turned while a host was stopped reached it only when the host processed again.
KEEL_TEST(clap_gui_an_edit_made_in_the_editor_asks_the_host_for_a_flush) {
    fc::Definition& definition = fc::definitionFor<keel::examples::ReferenceChain>();
    definition.createEditor = &ui::makeEditor<keel::examples::ReferenceChainEditor>;
    FakeHost host;
    const clap_plugin_t* plugin = fc::createPlugin(definition, &host.host);
    KEEL_REQUIRE(plugin != nullptr);
    KEEL_REQUIRE(plugin->init(plugin));
    const auto* gui = ext<clap_plugin_gui_t>(plugin, CLAP_EXT_GUI);
    KEEL_REQUIRE(gui != nullptr);
    KEEL_REQUIRE(gui->create(plugin, CLAP_WINDOW_API_WIN32, false));
    const HWND parent = CreateWindowExW(0, L"STATIC", L"host", WS_OVERLAPPEDWINDOW, 0, 0, 400, 300, nullptr, nullptr,
                                        GetModuleHandleW(nullptr), nullptr);
    KEEL_REQUIRE(parent != nullptr);
    clap_window_t window{};
    window.api = CLAP_WINDOW_API_WIN32;
    window.win32 = parent;
    KEEL_REQUIRE(gui->set_parent(plugin, &window));
    KEEL_CHECK(gui->show(plugin));
    static_cast<void>(runMessageLoop([] { return false; }, 0.2)); // several ticks with nothing waiting
    KEEL_CHECK_EQ(host.flushRequests, 0);

    // What a control's binding does on a press.
    processor::Instance* instance = fc::instanceOf(plugin);
    KEEL_REQUIRE(instance != nullptr);
    instance->bridge().setNormalized(0, 0.3f);
    const double waited = runMessageLoop([&] { return host.flushRequests > 0; }, 2.0);
    KEEL_CHECK(host.flushRequests >= 1);
    InputEvents none;
    OutputEvents out;
    ext<clap_plugin_params_t>(plugin, CLAP_EXT_PARAMS)->flush(plugin, &none.list, &out.list);
    KEEL_REQUIRE_EQ(out.items.size(), 1u);
    KEEL_CHECK_EQ(out.items[0]->type, static_cast<uint16_t>(CLAP_EVENT_PARAM_VALUE));
    KEEL_CHECK_EQ(out.at<clap_event_param_value_t>(0)->param_id, static_cast<clap_id>(instance->parameters().at(0).id.hash));
    std::printf("    the editor's tick asked for a flush %.0f ms after the edit\n", waited * 1000.0);
    gui->destroy(plugin);
    DestroyWindow(parent);
    definition.createEditor = nullptr;
    plugin->destroy(plugin);
}

namespace {

/// 300 x 200 device-independent pixels: all an editor needs to have a preferred size.
class SizedBlock final : public ui::Element {
public:
    ui::Size measure(const ui::BoxConstraints& constraints) override { return constraints.constrain({300.0f, 200.0f}); }
};

/// An editor that reflows between its preferred 300 x 200 and 900 x 700.
class ReflowingEditor final : public ui::Editor {
public:
    using ui::Editor::Editor;
    void build() override {
        ui::SizePolicy policy;
        policy.resizing = ui::Resizing::Reflow;
        policy.maximum = {900.0f, 700.0f};
        setSizePolicy(policy);
        scene().root().emplace<SizedBlock>();
    }
};

} // namespace

KEEL_TEST(clap_gui_resizes_a_reflowing_editor_with_the_host) {
    fc::Definition& definition = fc::definitionFor<keel::examples::ReferenceChain>();
    definition.createEditor = &ui::makeEditor<ReflowingEditor>;
    FakeHost host;
    host.offerGui = true;
    const clap_plugin_t* plugin = fc::createPlugin(definition, &host.host);
    KEEL_REQUIRE(plugin != nullptr);
    KEEL_REQUIRE(plugin->init(plugin));
    const auto* gui = static_cast<const clap_plugin_gui_t*>(plugin->get_extension(plugin, CLAP_EXT_GUI));
    KEEL_REQUIRE(gui != nullptr);
    KEEL_REQUIRE(gui->create(plugin, CLAP_WINDOW_API_WIN32, false));
    KEEL_CHECK(gui->set_scale(plugin, 1.0));
    uint32_t width = 0;
    uint32_t height = 0;
    KEEL_CHECK(gui->get_size(plugin, &width, &height));
    KEEL_CHECK_EQ(width, 300u);
    KEEL_CHECK_EQ(height, 200u);
    KEEL_CHECK(gui->can_resize(plugin));
    clap_gui_resize_hints_t hints{};
    KEEL_CHECK(gui->get_resize_hints(plugin, &hints));
    KEEL_CHECK(hints.can_resize_horizontally && hints.can_resize_vertically);
    KEEL_CHECK_FALSE(hints.preserve_aspect_ratio);
    // Each axis is held between the preferred size and the maximum, on its own.
    uint32_t w = 100u;
    uint32_t h = 5000u;
    KEEL_CHECK(gui->adjust_size(plugin, &w, &h));
    KEEL_CHECK_EQ(w, 300u);
    KEEL_CHECK_EQ(h, 700u);

    // The host makes its frame at the size get_size gave, and only then gives the editor a parent.
    const keel::formats::testing::PerMonitorThread aware;
    const HWND parent = keel::formats::testing::createHostFrame();
    KEEL_REQUIRE(parent != nullptr);
    host.frame = parent;
    KEEL_REQUIRE(keel::formats::testing::allocate(parent, static_cast<LONG>(width), static_cast<LONG>(height)));
    clap_window_t window{};
    window.api = CLAP_WINDOW_API_WIN32;
    window.win32 = parent;
    KEEL_REQUIRE(gui->set_parent(plugin, &window));
    const HWND child = GetWindow(parent, GW_CHILD);
    KEEL_REQUIRE(child != nullptr);
    const float scale = static_cast<float>(GetDpiForWindow(child)) / 96.0f;
    if (scale != 1.0f) {
        // The host was told 1 and the parent's monitor says otherwise: the host is asked for the right
        // size on its next main-thread turn, not from inside set_parent.
        KEEL_CHECK(host.callbacks > 0);
        KEEL_CHECK_EQ(host.resizeRequests, 0);
        plugin->on_main_thread(plugin);
        KEEL_CHECK_EQ(host.resizeRequests, 1);
    }
    using keel::formats::testing::clientOf;
    using keel::formats::testing::Pixels;
    KEEL_CHECK(clientOf(child) == clientOf(parent)); // the editor covers the frame
    KEEL_CHECK_EQ(clientOf(child).width, static_cast<LONG>(std::lround(300.0f * scale)));
    KEEL_CHECK_EQ(fc::instanceOf(plugin)->editorState().width, 0.0f); // opening is nobody's choice
    // Parented, the embedded window follows set_size to the pixel: the host resizes its frame and
    // then says so.
    uint32_t targetWidth = static_cast<uint32_t>(std::lround(640.0f * scale));
    uint32_t targetHeight = static_cast<uint32_t>(std::lround(480.0f * scale));
    KEEL_CHECK(gui->adjust_size(plugin, &targetWidth, &targetHeight));
    KEEL_REQUIRE(keel::formats::testing::allocate(parent, static_cast<LONG>(targetWidth), static_cast<LONG>(targetHeight)));
    KEEL_CHECK(gui->set_size(plugin, targetWidth, targetHeight));
    KEEL_CHECK(clientOf(child) == (Pixels{static_cast<LONG>(targetWidth), static_cast<LONG>(targetHeight)}));
    KEEL_CHECK(clientOf(child) == clientOf(parent));
    KEEL_CHECK(gui->get_size(plugin, &width, &height));
    KEEL_CHECK(width == targetWidth && height == targetHeight);
    // The size a person gave the editor belongs to the instance, which a project saves.
    const processor::Instance::EditorState recorded = fc::instanceOf(plugin)->editorState();
    KEEL_CHECK_NEAR(recorded.width, 640.0f, 1.0f);
    KEEL_CHECK_NEAR(recorded.height, 480.0f, 1.0f);

    // The product asks for a size of its own: the host is asked, and its yes is the resize - its
    // frame takes the size, with no set_size to follow.
    const int requestsBefore = host.resizeRequests;
    fc::instanceOf(plugin)->host().requestResize(500u, 400u);
    KEEL_CHECK_EQ(host.resizeRequests, requestsBefore + 1);
    KEEL_CHECK_EQ(host.requestedWidth, static_cast<uint32_t>(std::lround(500.0f * scale)));
    KEEL_CHECK_EQ(clientOf(child).width, static_cast<LONG>(host.requestedWidth));
    KEEL_CHECK(clientOf(child) == clientOf(parent));
    KEEL_CHECK_NEAR(fc::instanceOf(plugin)->editorState().width, 500.0f, 1.0f);
    // A host that says no leaves the editor as it was.
    host.acceptResize = false;
    fc::instanceOf(plugin)->host().requestResize(800u, 600u);
    KEEL_CHECK_EQ(clientOf(child).width, static_cast<LONG>(std::lround(500.0f * scale)));
    KEEL_CHECK(clientOf(child) == clientOf(parent));

    // Closed and opened again, the editor comes back at the size it was left at.
    gui->destroy(plugin);
    KEEL_REQUIRE(gui->create(plugin, CLAP_WINDOW_API_WIN32, false));
    KEEL_CHECK(gui->set_scale(plugin, static_cast<double>(scale)));
    KEEL_CHECK(gui->get_size(plugin, &width, &height));
    KEEL_CHECK_EQ(width, static_cast<uint32_t>(std::lround(500.0f * scale)));
    KEEL_CHECK_EQ(height, static_cast<uint32_t>(std::lround(400.0f * scale)));
    gui->destroy(plugin);
    DestroyWindow(parent);
    definition.createEditor = nullptr;
    plugin->destroy(plugin);
}

namespace {

/// An editor that states no size policy: fixed at its preferred 300 x 200, as every editor was before M64.
class FixedEditor final : public ui::Editor {
public:
    using ui::Editor::Editor;
    void build() override { scene().root().emplace<SizedBlock>(); }
};

} // namespace

KEEL_TEST(clap_gui_keeps_a_fixed_editor_at_its_size) {
    fc::Definition& definition = fc::definitionFor<keel::examples::ReferenceChain>();
    definition.createEditor = &ui::makeEditor<FixedEditor>;
    FakeHost host;
    host.offerGui = true;
    const clap_plugin_t* plugin = fc::createPlugin(definition, &host.host);
    KEEL_REQUIRE(plugin != nullptr);
    KEEL_REQUIRE(plugin->init(plugin));
    const auto* gui = static_cast<const clap_plugin_gui_t*>(plugin->get_extension(plugin, CLAP_EXT_GUI));
    KEEL_REQUIRE(gui != nullptr);
    KEEL_REQUIRE(gui->create(plugin, CLAP_WINDOW_API_WIN32, false));
    KEEL_CHECK(gui->set_scale(plugin, 1.5));
    KEEL_CHECK_FALSE(gui->can_resize(plugin));
    clap_gui_resize_hints_t hints{};
    KEEL_CHECK_FALSE(gui->get_resize_hints(plugin, &hints));
    uint32_t width = 1u;
    uint32_t height = 1u;
    KEEL_CHECK(gui->adjust_size(plugin, &width, &height));
    KEEL_CHECK_EQ(width, 450u);
    KEEL_CHECK_EQ(height, 300u);
    KEEL_CHECK(gui->set_size(plugin, 450u, 300u));
    KEEL_CHECK_FALSE(gui->set_size(plugin, 451u, 300u));
    // Nor can the product ask for another size, and nothing is recorded for the project.
    fc::instanceOf(plugin)->host().requestResize(600u, 400u);
    KEEL_CHECK_EQ(host.resizeRequests, 0);
    KEEL_CHECK_EQ(fc::instanceOf(plugin)->editorState().width, 0.0f);
    gui->destroy(plugin);
    definition.createEditor = nullptr;
    plugin->destroy(plugin);
}

namespace {

/// How wide ThemedBlock is, in the theme on show.
constexpr ui::ThemeKey kBlockWidth = ui::themeKey("metric.test.blockWidth");

/// 200 device-independent pixels high, and 300 wide unless the theme says otherwise.
class ThemedBlock final : public ui::Element {
public:
    ui::Size measure(const ui::BoxConstraints& constraints) override {
        return constraints.constrain({theme().metric(kBlockWidth, 300.0f), 200.0f});
    }
    void onThemeChanged() override { requestLayout(); }
};

/// An editor offering two appearances that want two sizes: narrow, its default, and wide.
class AppearingEditor final : public ui::Editor {
public:
    using ui::Editor::Editor;
    void build() override {
        ui::Theme wide = ui::Theme::defaultDark();
        wide.setMetric(kBlockWidth, 500.0f);
        appearance().offer({{"narrow", "Narrow", ui::Theme::defaultDark()}, {"wide", "Wide", wide}});
        scene().root().emplace<ThemedBlock>();
    }
};

/// APPDATA pointed at a folder of the test's own while it lives: a person's choices are read from
/// there, and nobody's own is read or written.
struct OwnUserData {
    std::filesystem::path path;
    std::wstring previous;
    bool had = false;
    OwnUserData() {
        std::error_code ec;
        path = std::filesystem::temp_directory_path(ec) / ("keel-clap-user-data-" + std::to_string(GetCurrentProcessId()));
        std::filesystem::create_directories(path, ec);
        if (const wchar_t* was = _wgetenv(L"APPDATA"); was != nullptr) {
            previous = was;
            had = true;
        }
        _wputenv_s(L"APPDATA", path.c_str());
    }
    ~OwnUserData() {
        _wputenv_s(L"APPDATA", had ? previous.c_str() : L"");
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
    OwnUserData(const OwnUserData&) = delete;
    OwnUserData& operator=(const OwnUserData&) = delete;
};

} // namespace

KEEL_TEST(clap_gui_opens_the_editor_in_the_appearance_the_person_chose) {
    // The person chose the wide appearance in an earlier session. The editor opens in it, at its
    // size, because the adapter remembers the choice before it asks the editor how big it is.
    const OwnUserData userData;
    fc::Definition& definition = fc::definitionFor<keel::examples::ReferenceChain>();
    definition.createEditor = &ui::makeEditor<AppearingEditor>;
    FakeHost host;
    host.offerGui = true;
    const clap_plugin_t* plugin = fc::createPlugin(definition, &host.host);
    KEEL_REQUIRE(plugin != nullptr);
    KEEL_REQUIRE(plugin->init(plugin));
    const processor::Spec& spec = fc::instanceOf(plugin)->spec();
    const std::string file = ui::interfacePreferencesFileFor(spec.vendor != nullptr ? spec.vendor : "", spec.name != nullptr ? spec.name : "");
    KEEL_REQUIRE(file.rfind(base::utf8FromPath(userData.path), 0) == 0); // the test's own folder
    const base::NonRealtime nrt;
    std::error_code ec;
    std::filesystem::create_directories(base::pathFromUtf8(file).parent_path(), ec);
    constexpr std::string_view kWide = "{\"appearance\": \"wide\"}";
    KEEL_REQUIRE(base::writeFile(nrt, file.c_str(), std::as_bytes(std::span<const char>(kWide.data(), kWide.size()))).ok());
    const auto* gui = static_cast<const clap_plugin_gui_t*>(plugin->get_extension(plugin, CLAP_EXT_GUI));
    KEEL_REQUIRE(gui != nullptr);
    KEEL_REQUIRE(gui->create(plugin, CLAP_WINDOW_API_WIN32, false));
    KEEL_CHECK(gui->set_scale(plugin, 1.0));
    uint32_t width = 0u;
    uint32_t height = 0u;
    KEEL_CHECK(gui->get_size(plugin, &width, &height));
    KEEL_CHECK_EQ(width, 500u);
    KEEL_CHECK_EQ(height, 200u);
    gui->destroy(plugin);
    // With nothing kept, the product's own default, and opening the editor writes nothing.
    std::filesystem::remove(base::pathFromUtf8(file), ec);
    KEEL_REQUIRE(gui->create(plugin, CLAP_WINDOW_API_WIN32, false));
    KEEL_CHECK(gui->set_scale(plugin, 1.0));
    KEEL_CHECK(gui->get_size(plugin, &width, &height));
    KEEL_CHECK_EQ(width, 300u);
    gui->destroy(plugin);
    KEEL_CHECK_FALSE(std::filesystem::exists(base::pathFromUtf8(file), ec));
    definition.createEditor = nullptr;
    plugin->destroy(plugin);
}

namespace {

/// The same two appearances, wide marked as the product's high-contrast one.
class ContrastEditor final : public ui::Editor {
public:
    using ui::Editor::Editor;
    void build() override {
        ui::Theme wide = ui::Theme::defaultDark();
        wide.setMetric(kBlockWidth, 500.0f);
        appearance().offer({{"narrow", "Narrow", ui::Theme::defaultDark()}, {.id = "wide", .name = "Wide", .theme = wide, .highContrast = true}});
        scene().root().emplace<ThemedBlock>();
    }
};

/// While it lives, the system's preferences are the test's, and the machine's are never read.
struct HeldPreferences {
    explicit HeldPreferences(bool highContrast) {
        ui::SystemPreferences preferences;
        preferences.highContrast = highContrast;
        ui::platform::setSystemPreferencesForTesting(preferences);
    }
    ~HeldPreferences() { ui::platform::setSystemPreferencesForTesting(std::nullopt); }
    HeldPreferences(const HeldPreferences&) = delete;
    HeldPreferences& operator=(const HeldPreferences&) = delete;
};

} // namespace

KEEL_TEST(clap_gui_opens_the_editor_in_high_contrast_while_the_system_asks) {
    // Windows' high contrast is read before the editor is sized (docs/VISUAL_SYSTEM.md §15): the
    // product's high-contrast appearance at its own size, or the one the person kept for those times.
    const OwnUserData userData;
    fc::Definition& definition = fc::definitionFor<keel::examples::ReferenceChain>();
    definition.createEditor = &ui::makeEditor<ContrastEditor>;
    FakeHost host;
    host.offerGui = true;
    const clap_plugin_t* plugin = fc::createPlugin(definition, &host.host);
    KEEL_REQUIRE(plugin != nullptr);
    KEEL_REQUIRE(plugin->init(plugin));
    const auto* gui = static_cast<const clap_plugin_gui_t*>(plugin->get_extension(plugin, CLAP_EXT_GUI));
    KEEL_REQUIRE(gui != nullptr);
    const auto widthOfNewEditor = [&] {
        uint32_t width = 0u;
        uint32_t height = 0u;
        if (gui->create(plugin, CLAP_WINDOW_API_WIN32, false)) {
            static_cast<void>(gui->set_scale(plugin, 1.0));
            static_cast<void>(gui->get_size(plugin, &width, &height));
            gui->destroy(plugin);
        }
        return width;
    };
    const processor::Spec& spec = fc::instanceOf(plugin)->spec();
    const std::string file = ui::interfacePreferencesFileFor(spec.vendor != nullptr ? spec.vendor : "", spec.name != nullptr ? spec.name : "");
    KEEL_REQUIRE(file.rfind(base::utf8FromPath(userData.path), 0) == 0); // the test's own folder
    {
        const HeldPreferences asked(true);
        KEEL_CHECK_EQ(widthOfNewEditor(), 500u);
        // The person chose narrow for those times in an earlier session.
        const base::NonRealtime nrt;
        std::error_code ec;
        std::filesystem::create_directories(base::pathFromUtf8(file).parent_path(), ec);
        constexpr std::string_view kNarrow = "{\"appearanceHighContrast\": \"narrow\"}";
        KEEL_REQUIRE(base::writeFile(nrt, file.c_str(), std::as_bytes(std::span<const char>(kNarrow.data(), kNarrow.size()))).ok());
        KEEL_CHECK_EQ(widthOfNewEditor(), 300u);
    }
    const HeldPreferences notAsked(false);
    KEEL_CHECK_EQ(widthOfNewEditor(), 300u);
    definition.createEditor = nullptr;
    plugin->destroy(plugin);
}

namespace {

/// The size the next ScreenEditor prefers, and how it resizes: set from the monitor the test runs
/// on, so that the editor exactly fills it wherever the test runs (the VST3 adapter's test of the
/// same name has the case it comes from, and looks at the window).
ui::Size gScreenSize{1280.0f, 800.0f};
ui::Resizing gScreenResizing = ui::Resizing::Zoom;

class ScreenBlock final : public ui::Element {
public:
    ui::Size measure(const ui::BoxConstraints& constraints) override { return constraints.constrain(gScreenSize); }
};

class ScreenEditor final : public ui::Editor {
public:
    using ui::Editor::Editor;
    void build() override {
        ui::SizePolicy policy;
        policy.resizing = gScreenResizing;
        policy.minimumZoom = 0.5f;
        policy.maximumZoom = 2.0f;
        policy.minimum = {gScreenSize.width * 0.5f, gScreenSize.height * 0.5f};
        setSizePolicy(policy);
        scene().root().emplace<ScreenBlock>();
    }
};

} // namespace

// An editor with nothing recorded, as big as the screen it opens on: get_size answers a size whose
// captioned frame fits the monitor's work area, set_parent on that monitor asks for nothing more, a
// host confirming the size records nothing, and a size the person chose opens as it was.
KEEL_TEST(clap_gui_an_editor_with_nothing_recorded_opens_within_its_monitor) {
    const DPI_AWARENESS_CONTEXT was = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    KEEL_REQUIRE(GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &monitor) != FALSE);
    const RECT work = monitor.rcWork;
    const LONG workWidth = work.right - work.left;
    const LONG workHeight = work.bottom - work.top;
    fc::Definition& definition = fc::definitionFor<keel::examples::ReferenceChain>();
    for (const ui::Resizing resizing : {ui::Resizing::Zoom, ui::Resizing::Reflow}) {
        definition.createEditor = &ui::makeEditor<ScreenEditor>;
        FakeHost host;
        host.offerGui = true;
        const clap_plugin_t* plugin = fc::createPlugin(definition, &host.host);
        KEEL_REQUIRE(plugin != nullptr);
        KEEL_REQUIRE(plugin->init(plugin));
        const auto* gui = static_cast<const clap_plugin_gui_t*>(plugin->get_extension(plugin, CLAP_EXT_GUI));
        KEEL_REQUIRE(gui != nullptr);
        const HWND parent = CreateWindowExW(0, L"STATIC", L"host", WS_OVERLAPPEDWINDOW, work.left, work.top, 400, 300, nullptr, nullptr,
                                            GetModuleHandleW(nullptr), nullptr);
        KEEL_REQUIRE(parent != nullptr);
        const UINT dpi = GetDpiForWindow(parent);
        const float scale = static_cast<float>(dpi) / 96.0f;
        gScreenResizing = resizing;
        gScreenSize = {static_cast<float>(monitor.rcMonitor.right - monitor.rcMonitor.left) / scale,
                       static_cast<float>(monitor.rcMonitor.bottom - monitor.rcMonitor.top) / scale};

        KEEL_REQUIRE(gui->create(plugin, CLAP_WINDOW_API_WIN32, false));
        KEEL_CHECK(gui->set_scale(plugin, static_cast<double>(scale)));
        uint32_t width = 0u;
        uint32_t height = 0u;
        KEEL_REQUIRE(gui->get_size(plugin, &width, &height));
        RECT outer{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
        AdjustWindowRectExForDpi(&outer, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
        std::printf("      %s: work area %ld x %ld at %.2fx; get_size %u x %u, the frame %ld x %ld\n",
                    resizing == ui::Resizing::Zoom ? "zoom" : "reflow", workWidth, workHeight, static_cast<double>(scale), width, height,
                    outer.right - outer.left, outer.bottom - outer.top);
        KEEL_CHECK(outer.right - outer.left <= workWidth);
        KEEL_CHECK(outer.bottom - outer.top <= workHeight);
        const LONG roomWidth = workWidth - static_cast<LONG>(std::ceil(16.0f * scale - 1e-4f));
        const LONG roomHeight = workHeight - static_cast<LONG>(std::ceil(80.0f * scale - 1e-4f));
        KEEL_CHECK(static_cast<LONG>(width) <= roomWidth && static_cast<LONG>(height) <= roomHeight);
        KEEL_CHECK(static_cast<LONG>(width) >= roomWidth - 1 || static_cast<LONG>(height) >= roomHeight - 1);

        // The host makes its frame at that size, and only then gives the editor a parent.
        SetWindowPos(parent, nullptr, work.left, work.top, outer.right - outer.left, outer.bottom - outer.top, SWP_NOZORDER | SWP_NOACTIVATE);
        KEEL_REQUIRE(keel::formats::testing::clientOf(parent) ==
                     (keel::formats::testing::Pixels{static_cast<LONG>(width), static_cast<LONG>(height)}));
        clap_window_t window{};
        window.api = CLAP_WINDOW_API_WIN32;
        window.win32 = parent;
        KEEL_REQUIRE(gui->set_parent(plugin, &window));
        plugin->on_main_thread(plugin);
        if (GetSystemMetrics(SM_CMONITORS) == 1) {
            KEEL_CHECK_EQ(host.resizeRequests, 0); // the same monitor, measured again: nothing to ask
        }
        uint32_t nowWidth = 0u;
        uint32_t nowHeight = 0u;
        KEEL_CHECK(gui->get_size(plugin, &nowWidth, &nowHeight));
        KEEL_CHECK(nowWidth == width && nowHeight == height);
        const HWND child = GetWindow(parent, GW_CHILD);
        KEEL_REQUIRE(child != nullptr);
        RECT client{};
        GetClientRect(child, &client);
        KEEL_CHECK_EQ(client.right, static_cast<LONG>(width));
        KEEL_CHECK_EQ(client.bottom, static_cast<LONG>(height));
        KEEL_CHECK(keel::formats::testing::clientOf(child) == keel::formats::testing::clientOf(parent)); // it covers the frame
        // A host confirming the size chooses nothing, and nothing is recorded for the project.
        KEEL_CHECK(gui->set_size(plugin, width, height));
        KEEL_CHECK_EQ(fc::instanceOf(plugin)->editorState().width, 0.0f);
        KEEL_CHECK_EQ(fc::instanceOf(plugin)->editorState().height, 0.0f);
        gui->destroy(plugin);

        // A size the person chose - the whole preferred size - opens as it was, room or not.
        fc::instanceOf(plugin)->setEditorState({gScreenSize.width, gScreenSize.height, 1.0f});
        KEEL_REQUIRE(gui->create(plugin, CLAP_WINDOW_API_WIN32, false));
        KEEL_CHECK(gui->set_scale(plugin, static_cast<double>(scale)));
        KEEL_REQUIRE(gui->get_size(plugin, &width, &height));
        KEEL_CHECK_EQ(width, static_cast<uint32_t>(monitor.rcMonitor.right - monitor.rcMonitor.left));
        KEEL_CHECK_EQ(height, static_cast<uint32_t>(monitor.rcMonitor.bottom - monitor.rcMonitor.top));
        gui->destroy(plugin);
        DestroyWindow(parent);
        definition.createEditor = nullptr;
        plugin->destroy(plugin);
    }
    SetThreadDpiAwarenessContext(was);
}

// ---- the editor and the host's frame (docs/adr/0047-resizable-editors.md, "The host's allocation") ---
//
// The same contract as the VST3 adapter's (formats/vst3/tests/vst3_adapter_test.cpp, where its
// history is told): whatever the host allocates, the editor's window has exactly those device pixels
// and get_size says so. The frame is sized BEFORE set_parent, and no test repairs it afterwards.
// clap.gui's requests go out on the host's next main-thread turn, so each test gives it that turn.

namespace {

using keel::formats::testing::allocate;
using keel::formats::testing::clientOf;
using keel::formats::testing::Pixels;

constexpr float kCoverWidth = 400.0f;
constexpr float kCoverHeight = 260.0f;

/// How the next CoverEditor resizes.
ui::Resizing gCoverResizing = ui::Resizing::Zoom;
/// The polls the editor has had: one for each tick of its window.
int gCoverPolls = 0;

/// 400 x 260 device-independent pixels that zoom 0.5 to 1.5, reflow between 200 x 130 and 600 x 390,
/// or stay as they are.
[[nodiscard]] ui::SizePolicy coverPolicy(ui::Resizing resizing) {
    ui::SizePolicy policy;
    policy.resizing = resizing;
    policy.minimumZoom = 0.5f;
    policy.maximumZoom = 1.5f;
    policy.minimum = {kCoverWidth * 0.5f, kCoverHeight * 0.5f};
    policy.maximum = {kCoverWidth * 1.5f, kCoverHeight * 1.5f};
    return policy;
}

class CoverBlock final : public ui::Element {
public:
    ui::Size measure(const ui::BoxConstraints& constraints) override { return constraints.constrain({kCoverWidth, kCoverHeight}); }
};

class CoverEditor final : public ui::Editor {
public:
    using ui::Editor::Editor;
    void build() override {
        setSizePolicy(coverPolicy(gCoverResizing));
        scene().root().emplace<CoverBlock>();
    }
    void onPoll() override { ++gCoverPolls; }
};

/// A plug-in with a CoverEditor and a host around it, made in the host's order: the editor, the
/// scale of the frame it will go in, the size. parent() then makes the frame and only after that
/// gives the editor its parent.
struct CoverHost {
    fc::Definition& definition = fc::definitionFor<keel::examples::ReferenceChain>();
    FakeHost host;
    const clap_plugin_t* plugin = nullptr;
    const clap_plugin_gui_t* gui = nullptr;
    HWND frame = nullptr;
    float scale = 1.0f;
    Pixels announced;
    ui::EditorSizing sizing;
    bool made = false;

    explicit CoverHost(ui::Resizing resizing) : sizing(coverPolicy(resizing), {kCoverWidth, kCoverHeight}) {
        gCoverResizing = resizing;
        gCoverPolls = 0;
        definition.createEditor = &ui::makeEditor<CoverEditor>;
        host.offerGui = true;
        plugin = fc::createPlugin(definition, &host.host);
        if (plugin == nullptr || !plugin->init(plugin)) {
            return;
        }
        gui = static_cast<const clap_plugin_gui_t*>(plugin->get_extension(plugin, CLAP_EXT_GUI));
        frame = keel::formats::testing::createHostFrame();
        if (gui == nullptr || frame == nullptr) {
            return;
        }
        host.frame = frame;
        scale = static_cast<float>(GetDpiForWindow(frame)) / 96.0f;
        uint32_t width = 0u;
        uint32_t height = 0u;
        made = gui->create(plugin, CLAP_WINDOW_API_WIN32, false) && gui->set_scale(plugin, static_cast<double>(scale)) &&
               gui->get_size(plugin, &width, &height);
        announced = {static_cast<LONG>(width), static_cast<LONG>(height)};
    }
    ~CoverHost() {
        if (plugin != nullptr) {
            if (gui != nullptr) {
                gui->destroy(plugin);
            }
            plugin->destroy(plugin);
        }
        if (frame != nullptr) {
            DestroyWindow(frame);
        }
        definition.createEditor = nullptr;
    }
    CoverHost(const CoverHost&) = delete;
    CoverHost& operator=(const CoverHost&) = delete;

    /// `dips` device-independent pixels in device pixels at the frame's scale.
    [[nodiscard]] LONG px(float dips) const { return std::lround(dips * scale); }
    /// The size the editor's policy holds `pixels` to.
    [[nodiscard]] Pixels fitted(Pixels pixels) const {
        const ui::PixelSize fit = sizing.fit({static_cast<std::uint32_t>(pixels.width), static_cast<std::uint32_t>(pixels.height)}, scale);
        return {static_cast<LONG>(fit.width), static_cast<LONG>(fit.height)};
    }
    /// The host's order: its frame at `pixels`, and only then set_parent.
    [[nodiscard]] bool parent(Pixels pixels) {
        clap_window_t window{};
        window.api = CLAP_WINDOW_API_WIN32;
        window.win32 = frame;
        return allocate(frame, pixels.width, pixels.height) && gui->set_parent(plugin, &window);
    }
    [[nodiscard]] HWND child() const { return GetWindow(frame, GW_CHILD); }
    [[nodiscard]] Pixels reported() const {
        uint32_t width = 0u;
        uint32_t height = 0u;
        static_cast<void>(gui->get_size(plugin, &width, &height));
        return {static_cast<LONG>(width), static_cast<LONG>(height)};
    }
    /// The frame's client area, the editor's window and get_size are one size: `size`.
    [[nodiscard]] bool coherentAt(Pixels size) const {
        return child() != nullptr && clientOf(frame) == size && clientOf(child()) == size && reported() == size;
    }
    /// The host resizes its frame and then sets the size.
    [[nodiscard]] bool send(Pixels pixels) {
        static_cast<void>(allocate(frame, pixels.width, pixels.height));
        return gui->set_size(plugin, static_cast<uint32_t>(pixels.width), static_cast<uint32_t>(pixels.height));
    }
    /// The host's main thread takes its turn: every callback the plug-in asked for, and those the
    /// answers ask for in turn. Bounded, so that a plug-in that never stopped asking would end a test.
    void turn() {
        for (int rounds = 0; host.callbacks > 0 && rounds < 64; ++rounds) {
            host.callbacks = 0;
            plugin->on_main_thread(plugin);
        }
    }
    /// Runs the host's message loop, with its main-thread turns, until `done`: a bound no scheduler
    /// delay reaches, so that a loaded machine is slow here and never wrong.
    [[nodiscard]] bool until(const std::function<bool()>& done) {
        static_cast<void>(runMessageLoop(
            [&] {
                turn();
                return done();
            },
            60.0));
        return done();
    }
    /// Until the editor's window has ticked `ticks` more times.
    [[nodiscard]] bool tick(int ticks = 3) {
        const int target = gCoverPolls + ticks;
        return until([&] { return gCoverPolls >= target; });
    }
};

} // namespace

// The frame is there before the editor is given its parent, at a size the host chose, and the host
// never calls set_size: the window covers it, and a host that listens is asked once for the size the
// policy allows.
KEEL_TEST(clap_gui_covers_the_frame_the_host_made_before_parenting) {
    const keel::formats::testing::PerMonitorThread aware;
    struct Shape {
        float width; ///< device-independent pixels; zero takes what get_size gave
        float height;
    };
    const Shape shapes[] = {{0.0f, 0.0f}, {500.0f, 325.0f}, {640.0f, 260.0f}, {400.0f, 420.0f}, {180.0f, 117.0f}, {700.0f, 455.0f}};
    enum class Host { Resizes, ResizesAndSetsSize, Refuses };
    int editors = 0;
    for (const ui::Resizing resizing : {ui::Resizing::Zoom, ui::Resizing::Reflow, ui::Resizing::Fixed}) {
        for (const Shape& shape : shapes) {
            for (const Host kind : {Host::Resizes, Host::ResizesAndSetsSize, Host::Refuses}) {
                if (resizing == ui::Resizing::Fixed && shape.width != 0.0f && shape.width != 640.0f) {
                    continue; // a fixed editor allows one size: its own, and one other shape, say it all
                }
                if (kind == Host::ResizesAndSetsSize && shape.width != 640.0f && shape.width != 180.0f) {
                    continue; // the host that also calls set_size, on two shapes
                }
                CoverHost host(resizing);
                KEEL_REQUIRE(host.made);
                host.host.acceptResize = kind != Host::Refuses;
                host.host.sizedPlugin = kind == Host::ResizesAndSetsSize ? host.plugin : nullptr;
                const Pixels made = shape.width == 0.0f ? host.announced : Pixels{host.px(shape.width), host.px(shape.height)};
                const Pixels allowed = host.fitted(made);
                const bool fits = allowed == made;
                KEEL_REQUIRE(host.parent(made));
                ++editors;
                // What set_parent alone made of it: the window covers the frame as the host made it,
                // and nothing has been asked from inside the host's own call.
                KEEL_CHECK(host.coherentAt(made));
                KEEL_CHECK_EQ(host.host.resizeRequests, 0);
                // The host's next main-thread turn: it is asked once for the allowed size.
                host.turn();
                const Pixels expected = !fits && kind != Host::Refuses ? allowed : made;
                KEEL_CHECK(host.coherentAt(expected));
                KEEL_CHECK_EQ(host.host.resizeRequests, fits ? 0 : 1);
                if (!fits) {
                    KEEL_CHECK(static_cast<LONG>(host.host.requestedWidth) == allowed.width &&
                               static_cast<LONG>(host.host.requestedHeight) == allowed.height);
                }
                // Nothing drifts, and a host that refused is not asked again, tick after tick.
                KEEL_CHECK(host.tick(4));
                KEEL_CHECK(host.coherentAt(expected));
                KEEL_CHECK_EQ(host.host.resizeRequests, fits ? 0 : 1);
                // Opening is nobody's choice: nothing is recorded for the project.
                KEEL_CHECK_EQ(fc::instanceOf(host.plugin)->editorState().width, 0.0f);
            }
        }
    }
    std::printf("      %d editors parented in frames made first, at %u dpi\n", editors, GetDpiForSystem());
}

// A host that sizes its frame and never says so: the editor's window follows on its next tick. And
// set_size: the window takes exactly the size it is given, the host is asked for the one the policy
// allows, and a size no window can have changes nothing.
KEEL_TEST(clap_gui_follows_its_frame_and_takes_the_size_it_is_set) {
    const keel::formats::testing::PerMonitorThread aware;
    for (const ui::Resizing resizing : {ui::Resizing::Zoom, ui::Resizing::Reflow}) {
        CoverHost host(resizing);
        KEEL_REQUIRE(host.made);
        KEEL_REQUIRE(host.parent(host.announced));
        KEEL_CHECK(host.tick());
        KEEL_CHECK(host.coherentAt(host.announced));
        const auto state = [&]() -> processor::Instance::EditorState { return fc::instanceOf(host.plugin)->editorState(); };
        const auto recorded = [&](Pixels pixels) {
            return resizing == ui::Resizing::Zoom
                       ? std::abs(state().zoom - static_cast<float>(pixels.width) / (kCoverWidth * host.scale)) < 0.01f
                       : std::abs(state().width - static_cast<float>(pixels.width) / host.scale) < 1.0f &&
                             std::abs(state().height - static_cast<float>(pixels.height) / host.scale) < 1.0f;
        };
        KEEL_CHECK_EQ(state().width, 0.0f);
        const Pixels dragged{host.px(500.0f), host.px(325.0f)};
        const Pixels wide{host.px(640.0f), host.px(260.0f)};
        const Pixels tall{host.px(400.0f), host.px(420.0f)};
        const Pixels large{host.px(700.0f), host.px(455.0f)};

        // The frame alone, to a size the policy allows: somebody dragged it, which is a choice.
        KEEL_REQUIRE(allocate(host.frame, dragged.width, dragged.height));
        KEEL_CHECK(host.until([&] { return host.coherentAt(dragged); }));
        KEEL_CHECK_EQ(host.host.resizeRequests, 0);
        KEEL_CHECK(recorded(dragged));
        // The window alone: it goes back to its frame.
        SetWindowPos(host.child(), nullptr, 0, 0, host.px(300.0f), host.px(200.0f), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        KEEL_CHECK(host.until([&] { return host.coherentAt(dragged); }));
        // The frame alone, to a size the policy would change: the host is asked and resizes itself.
        KEEL_REQUIRE(allocate(host.frame, wide.width, wide.height));
        KEEL_CHECK(host.until([&] { return host.host.resizeRequests == 1 && host.coherentAt(host.fitted(wide)); }));

        // set_size with a size the policy allows: taken, and recorded as the choice it is.
        KEEL_CHECK(host.send(dragged));
        KEEL_CHECK(host.coherentAt(dragged));
        KEEL_CHECK(recorded(dragged));
        // With one the policy would change, from a host that then follows: the window takes it at
        // once, the host is asked on its next turn, and what is recorded is the allowed size.
        KEEL_CHECK(host.send(tall));
        KEEL_CHECK(host.coherentAt(tall));
        KEEL_CHECK_EQ(host.host.resizeRequests, 1);
        host.turn();
        KEEL_CHECK_EQ(host.host.resizeRequests, 2);
        KEEL_CHECK(host.coherentAt(host.fitted(tall)));
        KEEL_CHECK(recorded(host.fitted(tall)));
        // From a host that refuses: the window keeps covering the frame; asked once, not again for
        // the same size, and not on ticks.
        host.host.acceptResize = false;
        KEEL_CHECK(host.send(large));
        host.turn();
        KEEL_CHECK(host.coherentAt(large));
        KEEL_CHECK_EQ(host.host.resizeRequests, 3);
        KEEL_CHECK(host.send(large));
        KEEL_CHECK(host.tick(4));
        KEEL_CHECK(host.coherentAt(large));
        KEEL_CHECK_EQ(host.host.resizeRequests, 3);

        // Sizes no window can have: refused, and nothing moves.
        KEEL_CHECK(host.send(dragged));
        const int requests = host.host.resizeRequests;
        const processor::Instance::EditorState before = state();
        KEEL_CHECK_FALSE(host.gui->set_size(host.plugin, 0u, 300u));
        KEEL_CHECK_FALSE(host.gui->set_size(host.plugin, 300u, 0u));
        KEEL_CHECK_FALSE(host.gui->set_size(host.plugin, 16385u, 300u));
        KEEL_CHECK_FALSE(host.gui->set_size(host.plugin, 300u, 4000000000u));
        host.turn();
        KEEL_CHECK(host.coherentAt(dragged));
        KEEL_CHECK_EQ(host.host.resizeRequests, requests);
        KEEL_CHECK(state().width == before.width && state().height == before.height && state().zoom == before.zoom);

        // A host that answers every request by taking yet another size the policy would change: it
        // is asked a bounded number of times in a row, and the window covers its frame throughout.
        int turns = 0;
        host.host.acceptResize = true;
        host.host.insideResize = [&] {
            const Pixels next = (++turns % 2) != 0 ? large : wide;
            host.host.grantWidth = static_cast<uint32_t>(next.width);
            host.host.grantHeight = static_cast<uint32_t>(next.height);
        };
        KEEL_CHECK(host.send(tall));
        KEEL_CHECK(host.tick(8));
        std::printf("      %s: a host that never settles was asked %d times\n", resizing == ui::Resizing::Zoom ? "zoom" : "reflow",
                    host.host.resizeRequests - requests);
        KEEL_CHECK(host.host.resizeRequests - requests >= 1 && host.host.resizeRequests - requests <= 4);
        KEEL_CHECK(host.coherentAt(clientOf(host.frame)));

        // And one that destroys the editor from inside a request: nothing is touched afterwards, and
        // the editor is made, parented and covered again.
        host.host.grantWidth = 0u;
        host.host.grantHeight = 0u;
        int destroyed = 0;
        host.host.insideResize = [&] {
            ++destroyed;
            host.gui->destroy(host.plugin);
        };
        KEEL_CHECK(host.send(dragged));
        KEEL_CHECK(host.send(wide));
        host.turn();
        KEEL_CHECK_EQ(destroyed, 1);
        KEEL_CHECK(host.child() == nullptr);
        host.host.insideResize = nullptr;
        host.host.acceptResize = false;
        KEEL_REQUIRE(host.gui->create(host.plugin, CLAP_WINDOW_API_WIN32, false));
        KEEL_REQUIRE(host.parent(wide));
        KEEL_CHECK(host.coherentAt(wide));
    }
}
#endif

namespace {

/// A model whose block is four chunk tasks, each writing a quarter into its own slot; the audio
/// thread sums the slots into every output sample (1.0 whoever ran the tasks).
class PoolModel : public processor::ModelBase {
public:
    static constexpr std::uint32_t kTasks = 4;

    [[nodiscard]] static const processor::Spec& spec() {
        static const processor::Spec kSpec = [] {
            processor::Spec s = GainModel::spec();
            s.id = "org.keel.test.pool";
            s.name = "Keel Pool Test";
            return s;
        }();
        return kSpec;
    }
    [[nodiscard]] base::Status configure(const processor::Configure&) { return tasks_.configure(nrt_, kTasks, {}); }
    [[nodiscard]] processor::ProcessStatus process(processor::Block& block) noexcept {
        if (block.outputs.empty() || block.rt == nullptr) {
            return processor::ProcessStatus::Error;
        }
        for (float& slot : slots_) {
            slot = 0.0f;
        }
        workersOffered_ = block.workers != nullptr ? block.workers->workerCount() : 0;
        const rt::Executor::Outcome outcome = executor_.run(tasks_, block.workers, rt::TaskFunction{&PoolModel::task, this}, *block.rt, block.budgetNanos);
        float sum = 0.0f;
        for (const float slot : slots_) {
            sum += slot;
        }
        const audio::View<float> out = block.outputs[0].audio;
        for (std::uint32_t c = 0; c < out.numChannels(); ++c) {
            for (std::uint32_t f = 0; f < block.frames; ++f) {
                out.data(c)[f] = outcome == rt::Executor::Outcome::Completed ? sum : -1.0f;
            }
        }
        return processor::ProcessStatus::Continue;
    }
    [[nodiscard]] const rt::Executor& executor() const noexcept { return executor_; }

private:
public:
    /// Tasks that found flush-to-zero on, over the model's life (RS-11: every host-pool task runs
    /// inside a scope of its own).
    [[nodiscard]] std::uint32_t flushingTasks() const noexcept { return flushingTasks_.load(); }
    /// The workers the block's source said it adds, and the largest worker index a task was run as.
    [[nodiscard]] std::uint32_t workersOffered() const noexcept { return workersOffered_; }
    [[nodiscard]] std::uint32_t largestWorker() const noexcept { return largestWorker_.load(); }

private:
    static void task(void* context, std::uint32_t index, std::uint32_t worker, rt::Realtime&) noexcept {
        auto& self = *static_cast<PoolModel*>(context);
        self.slots_[index] = 0.25f;
        std::uint32_t seen = self.largestWorker_.load();
        while (worker > seen && !self.largestWorker_.compare_exchange_weak(seen, worker)) {
        }
        if (rt::DenormalGuard::isFlushEnabled()) {
            self.flushingTasks_.fetch_add(1);
        }
    }
    std::atomic<std::uint32_t> flushingTasks_{0};
    std::atomic<std::uint32_t> largestWorker_{0};
    std::uint32_t workersOffered_ = 0;
    base::NonRealtime nrt_;
    rt::TaskSet tasks_;
    rt::Executor executor_;
    float slots_[kTasks] = {};
};

static_assert(processor::Model<PoolModel>);

} // namespace

KEEL_TEST(clap_thread_pool_extension_runs_tasks_on_the_host) {
    for (const bool offered : {true, false}) {
        FakeHost host;
        host.offerThreadPool = offered;
        const clap_plugin_entry_t entry = fc::entryFor<PoolModel>();
        KEEL_REQUIRE(entry.init("test"));
        const auto* factory = static_cast<const clap_plugin_factory_t*>(entry.get_factory(CLAP_PLUGIN_FACTORY_ID));
        const clap_plugin_t* p = factory->create_plugin(factory, &host.host, PoolModel::spec().id);
        KEEL_REQUIRE(p != nullptr);
        host.poolPlugin = p;
        KEEL_REQUIRE(p->init(p));
        KEEL_CHECK(p->get_extension(p, CLAP_EXT_THREAD_POOL) != nullptr); // the plugin side is always there
        KEEL_REQUIRE(p->activate(p, 48000.0, 1, Buffers::kFrames));
        KEEL_REQUIRE(p->start_processing(p));
        Buffers buffers;
        InputEvents in;
        OutputEvents out;
        clap_process_t process{};
        process.steady_time = 0;
        process.frames_count = Buffers::kFrames;
        process.audio_inputs = &buffers.in;
        process.audio_outputs = &buffers.out;
        process.audio_inputs_count = 1;
        process.audio_outputs_count = 1;
        process.in_events = &in.list;
        process.out_events = &out.list;
        host.mainThread = false;
        {
            rt::DenormalsPreserved hostMode; // so a task that finds flushing on was given it by Keel
            for (int block = 0; block < 3; ++block) {
                KEEL_CHECK_EQ(p->process(p, &process), static_cast<clap_process_status>(CLAP_PROCESS_CONTINUE));
                KEEL_CHECK_NEAR(buffers.outL[7], 1.0f, 0.0f);
                KEEL_CHECK_NEAR(buffers.outR[Buffers::kFrames - 1], 1.0f, 0.0f);
                process.steady_time += Buffers::kFrames;
            }
        }
        host.mainThread = true;
        const PoolModel* model = fc::instanceOf(p)->modelAs<PoolModel>();
        KEEL_REQUIRE(model != nullptr);
        KEEL_CHECK_EQ(model->flushingTasks(), 3u * PoolModel::kTasks); // on the host's threads too
        if (offered) {
            KEEL_CHECK_EQ(host.execRequests.load(), 3);     // one level per block
            KEEL_CHECK_EQ(host.execCalls.load(), 3 * 4);    // every task through the host
            KEEL_CHECK_EQ(model->executor().stats().parallelBlocks, std::uint64_t{3});
            // A task's worker index is at most the count the source gives: a product sizes its
            // per-worker scratch by it. The host pool said 1 and ran tasks as workers 1 to 4.
            KEEL_CHECK_EQ(model->largestWorker(), PoolModel::kTasks);
            KEEL_CHECK(model->largestWorker() <= model->workersOffered());
            std::printf("  host pool: %u workers offered, tasks ran as workers up to %u\n", model->workersOffered(), model->largestWorker());
        } else {
            KEEL_CHECK_EQ(host.execCalls.load(), 0);
            KEEL_CHECK_EQ(model->executor().stats().serialBlocks, std::uint64_t{3});
        }
        p->stop_processing(p);
        p->deactivate(p);
        p->destroy(p);
        entry.deinit();
    }
}

// ---- clap.preset-load (docs/PRESETS.md) --------------------------------------------------------------
#include <keel/base/file.hpp>
#include <clap/ext/preset-load.h>
#include <clap/factory/preset-discovery.h>
#include <filesystem>
#include <system_error>

KEEL_TEST(clap_preset_load_reads_a_preset_file_and_tells_the_host) {
    Rig rig;
    KEEL_REQUIRE(rig.plugin != nullptr);
    const clap_plugin_t* p = rig.plugin;
    const auto* load = ext<clap_plugin_preset_load_t>(p, CLAP_EXT_PRESET_LOAD);
    KEEL_REQUIRE(load != nullptr);
    KEEL_CHECK(ext<clap_plugin_preset_load_t>(p, CLAP_EXT_PRESET_LOAD_COMPAT) == load);

    // A hand-written preset file: the keel-preset envelope around the instance's state.
    const std::string text = "{\"format\": \"keel-preset\", \"formatVersion\": 1, \"meta\": {\"name\": \"Half\"}, "
                             "\"modules\": {\"format\": \"keel-instance\", \"formatVersion\": 1, \"parameters\": {\"gain.gain\": 0.5}}}";
    std::error_code ec;
    // A name of this run's own: other sessions' gates run this binary at the same moment, and a shared name let
    // one run delete the file another was about to load (High Wired Nerves found the same in its tests, 2026-10-04).
    const std::filesystem::path path =
        std::filesystem::temp_directory_path(ec) /
        ("keel-clap-preset-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".keelpreset");
    const std::string location = path.string();
    keel::base::NonRealtime nrt;
    KEEL_REQUIRE(keel::base::writeFile(nrt, location.c_str(), std::as_bytes(std::span<const char>(text.data(), text.size()))).ok());

    KEEL_CHECK(load->from_location(p, CLAP_PRESET_DISCOVERY_LOCATION_FILE, location.c_str(), nullptr));
    KEEL_CHECK_EQ(rig.host.presetLoads, 1);
    KEEL_CHECK_EQ(rig.host.presetErrors, 0);
    KEEL_CHECK(rig.host.lastPresetLocation == location);
    KEEL_CHECK(rig.host.dirtyMarks >= 1);

    // The value arrived: the params extension reads it back.
    const auto* params = ext<clap_plugin_params_t>(p, CLAP_EXT_PARAMS);
    KEEL_REQUIRE(params != nullptr);
    bool found = false;
    for (uint32_t i = 0; i < params->count(p); ++i) {
        clap_param_info_t info{};
        KEEL_REQUIRE(params->get_info(p, i, &info));
        if (std::strcmp(info.name, "Gain") == 0) {
            double value = 0.0;
            KEEL_REQUIRE(params->get_value(p, info.id, &value));
            KEEL_CHECK_NEAR(value, 0.5, 1e-6);
            found = true;
        }
    }
    KEEL_CHECK(found);

    // A missing file fails and the host hears why; plugin (embedded) locations are refused.
    KEEL_CHECK_FALSE(load->from_location(p, CLAP_PRESET_DISCOVERY_LOCATION_FILE, "no/such.keelpreset", nullptr));
    KEEL_CHECK_EQ(rig.host.presetErrors, 1);
    KEEL_CHECK_FALSE(load->from_location(p, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, "Init"));
    KEEL_CHECK_EQ(rig.host.presetErrors, 2);
    KEEL_CHECK_EQ(rig.host.presetLoads, 1);
    std::filesystem::remove(path, ec);
}

// ---- clap.preset-discovery-factory (docs/PRESETS.md §3) -------------------------------------------------
#include <keel/examples/poly_synth.hpp>

namespace {

/// A host's indexer: records the file types and locations a provider declares.
struct FakeIndexer {
    clap_preset_discovery_indexer_t indexer{};
    std::vector<std::string> filetypes;
    std::vector<std::pair<uint32_t, std::string>> locations; ///< (kind, location or "")

    FakeIndexer() {
        indexer.clap_version = CLAP_VERSION_INIT;
        indexer.name = "Keel fake indexer";
        indexer.vendor = "Keel";
        indexer.url = "";
        indexer.version = "0";
        indexer.indexer_data = this;
        indexer.declare_filetype = [](const clap_preset_discovery_indexer_t* i, const clap_preset_discovery_filetype_t* f) {
            self(i).filetypes.emplace_back(f->file_extension != nullptr ? f->file_extension : "");
            return true;
        };
        indexer.declare_location = [](const clap_preset_discovery_indexer_t* i, const clap_preset_discovery_location_t* l) {
            self(i).locations.emplace_back(l->kind, l->location != nullptr ? l->location : "");
            return true;
        };
        indexer.declare_soundpack = [](const clap_preset_discovery_indexer_t*, const clap_preset_discovery_soundpack_t*) { return true; };
        indexer.get_extension = [](const clap_preset_discovery_indexer_t*, const char*) -> const void* { return nullptr; };
    }
    static FakeIndexer& self(const clap_preset_discovery_indexer_t* i) { return *static_cast<FakeIndexer*>(i->indexer_data); }
};

/// A host's metadata receiver: one record per begin_preset.
struct FakeReceiver {
    struct Preset {
        std::string name;
        std::string loadKey;
        std::string pluginId;
        std::string creator;
        uint32_t flags = 0;
        std::vector<std::string> features;
    };
    clap_preset_discovery_metadata_receiver_t receiver{};
    std::vector<Preset> presets;
    int errors = 0;

    FakeReceiver() {
        receiver.receiver_data = this;
        receiver.on_error = [](const clap_preset_discovery_metadata_receiver_t* r, int32_t, const char*) { ++self(r).errors; };
        receiver.begin_preset = [](const clap_preset_discovery_metadata_receiver_t* r, const char* name, const char* key) {
            Preset preset;
            preset.name = name != nullptr ? name : "";
            preset.loadKey = key != nullptr ? key : "";
            self(r).presets.push_back(preset);
            return true;
        };
        receiver.add_plugin_id = [](const clap_preset_discovery_metadata_receiver_t* r, const clap_universal_plugin_id_t* id) {
            self(r).presets.back().pluginId = id->id;
        };
        receiver.set_soundpack_id = [](const clap_preset_discovery_metadata_receiver_t*, const char*) {};
        receiver.set_flags = [](const clap_preset_discovery_metadata_receiver_t* r, uint32_t flags) { self(r).presets.back().flags = flags; };
        receiver.add_creator = [](const clap_preset_discovery_metadata_receiver_t* r, const char* c) { self(r).presets.back().creator = c; };
        receiver.set_description = [](const clap_preset_discovery_metadata_receiver_t*, const char*) {};
        receiver.set_timestamps = [](const clap_preset_discovery_metadata_receiver_t*, clap_timestamp, clap_timestamp) {};
        receiver.add_feature = [](const clap_preset_discovery_metadata_receiver_t* r, const char* f) { self(r).presets.back().features.emplace_back(f); };
        receiver.add_extra_info = [](const clap_preset_discovery_metadata_receiver_t*, const char*, const char*) {};
    }
    static FakeReceiver& self(const clap_preset_discovery_metadata_receiver_t* r) { return *static_cast<FakeReceiver*>(r->receiver_data); }
};

} // namespace

KEEL_TEST(clap_preset_discovery_lists_factory_and_user_presets_and_loads_by_key) {
    const clap_plugin_entry_t entry = fc::entryFor<examples::PolySynth>();
    KEEL_REQUIRE(entry.init("test"));
    const auto* factory = static_cast<const clap_preset_discovery_factory_t*>(entry.get_factory(CLAP_PRESET_DISCOVERY_FACTORY_ID));
    KEEL_REQUIRE(factory != nullptr);
    KEEL_CHECK(entry.get_factory(CLAP_PRESET_DISCOVERY_FACTORY_ID_COMPAT) == factory);
    KEEL_CHECK_EQ(factory->count(factory), 1u);
    const clap_preset_discovery_provider_descriptor_t* desc = factory->get_descriptor(factory, 0);
    KEEL_REQUIRE(desc != nullptr);
    KEEL_CHECK(std::string(desc->id) == std::string(examples::PolySynth::spec().id) + ".presets");
    KEEL_CHECK(factory->get_descriptor(factory, 1) == nullptr);

    FakeIndexer indexer;
    KEEL_CHECK(factory->create(factory, &indexer.indexer, "no.such.provider") == nullptr);
    const clap_preset_discovery_provider_t* provider = factory->create(factory, &indexer.indexer, desc->id);
    KEEL_REQUIRE(provider != nullptr);
    KEEL_CHECK(provider->desc == desc);
    KEEL_REQUIRE(provider->init(provider));
    KEEL_REQUIRE_EQ(indexer.filetypes.size(), std::size_t{1});
    KEEL_CHECK(indexer.filetypes[0] == "keelpreset");
    // Two file locations: the factory presets installed as files, and the user directory.
    KEEL_REQUIRE_EQ(indexer.locations.size(), std::size_t{2});
    KEEL_CHECK_EQ(indexer.locations[0].first, static_cast<uint32_t>(CLAP_PRESET_DISCOVERY_LOCATION_FILE));
    KEEL_CHECK_EQ(indexer.locations[1].first, static_cast<uint32_t>(CLAP_PRESET_DISCOVERY_LOCATION_FILE));
    KEEL_CHECK(indexer.locations[0].second.ends_with("/Factory"));
    KEEL_CHECK(indexer.locations[1].second.ends_with("/Presets"));
    std::error_code installed;
    const std::filesystem::path factoryDir(fc::nativeFileLocation(indexer.locations[0].second.c_str()));
    KEEL_CHECK(std::filesystem::exists(factoryDir / "Pad.keelpreset", installed));
    KEEL_CHECK(std::filesystem::exists(factoryDir / "Pluck.keelpreset", installed));
    FakeReceiver installedPreset;
    KEEL_CHECK(provider->get_metadata(provider, CLAP_PRESET_DISCOVERY_LOCATION_FILE, (factoryDir / "Pad.keelpreset").string().c_str(), &installedPreset.receiver));
    KEEL_REQUIRE_EQ(installedPreset.presets.size(), std::size_t{1});
    KEEL_CHECK(installedPreset.presets[0].name == "Pad");
    KEEL_CHECK_EQ(installedPreset.presets[0].flags, 0u); // inherited from the location

    // The embedded factory presets as a container (hosts that ask for the plugin location), with their metadata.
    FakeReceiver factoryPresets;
    KEEL_CHECK(provider->get_metadata(provider, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, &factoryPresets.receiver));
    KEEL_REQUIRE_EQ(factoryPresets.presets.size(), std::size_t{3});
    KEEL_CHECK(factoryPresets.presets[0].name == "Init");
    KEEL_CHECK(factoryPresets.presets[1].name == "Pad");
    KEEL_CHECK(factoryPresets.presets[1].loadKey == "Pad");
    KEEL_CHECK(factoryPresets.presets[1].pluginId == examples::PolySynth::spec().id);
    KEEL_CHECK_EQ(factoryPresets.presets[1].flags, static_cast<uint32_t>(CLAP_PRESET_DISCOVERY_IS_FACTORY_CONTENT));
    KEEL_CHECK(factoryPresets.presets[1].creator == "Keel");
    KEEL_CHECK(factoryPresets.presets[1].features.size() >= 3); // its tags and the plugin's categories
    KEEL_CHECK_EQ(factoryPresets.errors, 0);

    // A user preset file: its envelope's metadata, flagged as user content.
    const std::string text = "{\"format\": \"keel-preset\", \"formatVersion\": 1, \"meta\": {\"name\": \"Mine\", \"author\": \"Me\", \"tags\": [\"Lead\"]}, "
                             "\"modules\": {\"format\": \"keel-instance\", \"formatVersion\": 1, \"parameters\": {\"synth.gain\": -20}}}";
    std::error_code ec;
    // A name of this run's own, as in the preset-load test above.
    const std::filesystem::path path =
        std::filesystem::temp_directory_path(ec) /
        ("keel-clap-discovery-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".keelpreset");
    const std::string location = path.string();
    keel::base::NonRealtime nrt;
    KEEL_REQUIRE(keel::base::writeFile(nrt, location.c_str(), std::as_bytes(std::span<const char>(text.data(), text.size()))).ok());
    FakeReceiver userPresets;
    KEEL_CHECK(provider->get_metadata(provider, CLAP_PRESET_DISCOVERY_LOCATION_FILE, location.c_str(), &userPresets.receiver));
    KEEL_REQUIRE_EQ(userPresets.presets.size(), std::size_t{1});
    KEEL_CHECK(userPresets.presets[0].name == "Mine");
    KEEL_CHECK(userPresets.presets[0].loadKey.empty());
    KEEL_CHECK_EQ(userPresets.presets[0].flags, 0u); // a file's flags come from its location
    KEEL_REQUIRE(!userPresets.presets[0].features.empty());
    KEEL_CHECK(userPresets.presets[0].features[0] == "Lead");
    // Hosts spell absolute Windows paths with a leading slash and forward slashes; both forms open.
    FakeReceiver hostForm;
    KEEL_CHECK(provider->get_metadata(provider, CLAP_PRESET_DISCOVERY_LOCATION_FILE, fc::hostFileLocation(location).c_str(), &hostForm.receiver));
    KEEL_CHECK_EQ(hostForm.presets.size(), std::size_t{1});
    KEEL_CHECK(fc::nativeFileLocation(fc::hostFileLocation(location).c_str()) == fc::hostFileLocation(location).substr(location.size() > 1 && location[1] == ':' ? 1 : 0));
    FakeReceiver missing;
    KEEL_CHECK_FALSE(provider->get_metadata(provider, CLAP_PRESET_DISCOVERY_LOCATION_FILE, "no/such.keelpreset", &missing.receiver));
    KEEL_CHECK_EQ(missing.errors, 1);
    std::filesystem::remove(path, ec);
    provider->destroy(provider);

    // The plugin loads an embedded preset by the load key the provider gave out.
    FakeHost host;
    const auto* plugins = static_cast<const clap_plugin_factory_t*>(entry.get_factory(CLAP_PLUGIN_FACTORY_ID));
    const clap_plugin_t* plugin = plugins->create_plugin(plugins, &host.host, examples::PolySynth::spec().id);
    KEEL_REQUIRE(plugin != nullptr);
    KEEL_REQUIRE(plugin->init(plugin));
    const auto* load = ext<clap_plugin_preset_load_t>(plugin, CLAP_EXT_PRESET_LOAD);
    KEEL_REQUIRE(load != nullptr);
    KEEL_CHECK(load->from_location(plugin, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, "Pad"));
    KEEL_CHECK_EQ(host.presetLoads, 1);
    const auto* params = ext<clap_plugin_params_t>(plugin, CLAP_EXT_PARAMS);
    double unison = 0.0;
    KEEL_REQUIRE(params->get_value(plugin, examples::PolySynth::kUnisonId.hash, &unison));
    KEEL_CHECK_NEAR(unison, 3.0, 1e-6); // Pad: three unison voices
    KEEL_CHECK_FALSE(load->from_location(plugin, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, "NoSuch"));
    KEEL_CHECK_EQ(host.presetErrors, 1);
    plugin->destroy(plugin);
    entry.deinit();
}

#include <keel/presets/library.hpp>

#include <cstdlib>

namespace {

/// Points the per-user data directory (presets::userDataDirectory) at a folder of this process's
/// own while it lives. Other sessions' gates run this binary at the same moment under the same
/// account, so a test that changes what is in the product's data folder must not share it.
class PrivateDataDirectory {
public:
#if defined(_WIN32)
    static constexpr const char* kVariable = "APPDATA";
#elif defined(__APPLE__)
    static constexpr const char* kVariable = "HOME"; // + /Library/Application Support
#else
    static constexpr const char* kVariable = "XDG_DATA_HOME";
#endif

    PrivateDataDirectory() {
        std::error_code ec;
        const std::filesystem::path temp = std::filesystem::temp_directory_path(ec);
        for (int n = 0; n < 1000 && folder_.empty(); ++n) { // create_directory claims a name atomically
            const std::filesystem::path candidate = temp / ("keel-clap-data-" + std::to_string(n));
            if (std::filesystem::create_directory(candidate, ec)) {
                folder_ = candidate;
            }
        }
        if (const char* value = std::getenv(kVariable); value != nullptr) {
            saved_ = value;
            hadValue_ = true;
        }
        set(folder_.string().c_str());
    }
    ~PrivateDataDirectory() {
        set(hadValue_ ? saved_.c_str() : nullptr);
        std::error_code ec;
        std::filesystem::remove_all(folder_, ec);
    }
    PrivateDataDirectory(const PrivateDataDirectory&) = delete;
    PrivateDataDirectory& operator=(const PrivateDataDirectory&) = delete;

    [[nodiscard]] bool ready() const noexcept { return !folder_.empty(); }

private:
    static void set(const char* value) {
#if defined(_WIN32)
        static_cast<void>(_putenv_s(kVariable, value != nullptr ? value : ""));
#else
        static_cast<void>(value != nullptr ? setenv(kVariable, value, 1) : unsetenv(kVariable));
#endif
    }

    std::filesystem::path folder_;
    std::string saved_;
    bool hadValue_ = false;
};

} // namespace

KEEL_TEST(clap_preset_discovery_removes_only_factory_presets_it_installed_and_no_longer_ships) {
    // Hosts list everything in the factory folder as factory content, so a preset a later build
    // drops or renames would stay in their browsers for good (A Moment In Time found an old
    // Cloud.keelpreset still there). The provider removes what its record says an earlier build
    // installed, and nothing else: not a file someone else put there, not a path outside the folder.
    PrivateDataDirectory data;
    KEEL_REQUIRE(data.ready());
    const std::string directory = presets::defaultFactoryDirectory(examples::PolySynth::spec().vendor, examples::PolySynth::spec().name);
    KEEL_REQUIRE(!directory.empty());
    const std::filesystem::path folder(directory);
    const std::string record = directory + ".installed";
    base::NonRealtime nrt;
    const auto write = [&nrt](const std::string& path, std::string_view text) {
        return base::writeFile(nrt, path.c_str(), std::as_bytes(std::span<const char>(text.data(), text.size()))).ok();
    };
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    // Removed: an earlier build's presets, one named with a leading dot (safeFileName keeps it) and
    // one whose record line ends in CR. Kept: a file the provider did not install, and the files
    // record lines try to reach outside the folder by each route installable() refuses - a
    // separator with no leading dot, a backslash, a drive path. Stuck.keelpreset cannot be removed
    // (a directory with a file in it) and must stay in the record for the next indexing.
    const std::string gone = (folder / "Gone.keelpreset").string();
    const std::string hidden = (folder / ".Hidden.keelpreset").string();
    const std::string crlf = (folder / "Crlf.keelpreset").string();
    const std::string mine = (folder / "Mine.keelpreset").string();
    const std::string outside = (folder.parent_path() / "Escape.keelpreset").string();
    const std::string absolute = (folder.parent_path().parent_path() / "Absolute.keelpreset").string();
    const std::filesystem::path stuck = folder / "Stuck.keelpreset";
    KEEL_REQUIRE(write(gone, "an earlier build's preset"));
    KEEL_REQUIRE(write(hidden, "an earlier build's preset"));
    KEEL_REQUIRE(write(crlf, "an earlier build's preset"));
    KEEL_REQUIRE(write(mine, "not the provider's"));
    KEEL_REQUIRE(write(outside, "outside the folder"));
    KEEL_REQUIRE(write(absolute, "outside the folder"));
    KEEL_REQUIRE(std::filesystem::create_directories(stuck, ec));
    KEEL_REQUIRE(write((stuck / "inside").string(), "keeps the directory from being removed"));
    KEEL_REQUIRE(write(record, "Pad.keelpreset\nGone.keelpreset\n.Hidden.keelpreset\nCrlf.keelpreset\r\n../Escape.keelpreset\n"
                               "sub/../../Escape.keelpreset\nsub\\..\\..\\Escape.keelpreset\n" + absolute + "\nStuck.keelpreset\n"));

    const clap_plugin_entry_t entry = fc::entryFor<examples::PolySynth>();
    KEEL_REQUIRE(entry.init("test"));
    const auto* factory = static_cast<const clap_preset_discovery_factory_t*>(entry.get_factory(CLAP_PRESET_DISCOVERY_FACTORY_ID));
    KEEL_REQUIRE(factory != nullptr);
    FakeIndexer indexer;
    const clap_preset_discovery_provider_t* provider = factory->create(factory, &indexer.indexer, factory->get_descriptor(factory, 0)->id);
    KEEL_REQUIRE(provider != nullptr);
    KEEL_CHECK(provider->init(provider));
    provider->destroy(provider);
    entry.deinit();

    const auto state = [&ec](const std::string& path) { return std::filesystem::exists(path, ec) ? "there" : "gone"; };
    std::printf("  Gone %s, .Hidden %s, Crlf %s | Mine %s, Escape %s, Absolute %s, Stuck %s\n", state(gone), state(hidden), state(crlf),
                state(mine), state(outside), state(absolute), state(stuck.string()));
    KEEL_CHECK(!std::filesystem::exists(gone, ec));
    KEEL_CHECK(!std::filesystem::exists(hidden, ec));
    KEEL_CHECK(!std::filesystem::exists(crlf, ec));
    KEEL_CHECK(std::filesystem::exists(mine, ec));
    KEEL_CHECK(std::filesystem::exists(outside, ec));
    KEEL_CHECK(std::filesystem::exists(absolute, ec));
    KEEL_CHECK(std::filesystem::exists(stuck, ec));
    for (const char* shipped : {"Init.keelpreset", "Pad.keelpreset", "Pluck.keelpreset"}) {
        KEEL_CHECK(std::filesystem::exists(folder / shipped, ec));
    }
    // The record now names what this build installed, and the name it could not remove.
    const base::Result<std::vector<std::byte>> after = base::readFile(nrt, record.c_str());
    KEEL_REQUIRE(after.ok());
    KEEL_CHECK_EQ(std::string(reinterpret_cast<const char*>(after.value().data()), after.value().size()),
                  std::string("Init.keelpreset\nPad.keelpreset\nPluck.keelpreset\nStuck.keelpreset\n"));
}

KEEL_TEST(clap_processes_64_bit_buffers_by_converting_at_the_boundary) {
    // Keel's engine is single-precision throughout, so a 64-bit buffer is narrowed on the way in
    // and widened on the way out and is otherwise the same block. That is testable exactly: the
    // same input through both widths must give bit-identical output.
    Rig rig;
    KEEL_REQUIRE(rig.plugin != nullptr);
    const clap_plugin_t* p = rig.plugin;
    const auto* audio = ext<clap_plugin_audio_ports_t>(p, CLAP_EXT_AUDIO_PORTS);
    KEEL_REQUIRE(audio != nullptr);
    clap_audio_port_info_t info{};
    KEEL_REQUIRE(audio->get(p, 0, true, &info));
    KEEL_CHECK((info.flags & CLAP_AUDIO_PORT_SUPPORTS_64BITS) != 0);
    KEEL_CHECK((info.flags & CLAP_AUDIO_PORT_PREFERS_64BITS) == 0); // we do not prefer what we convert away
    KEEL_REQUIRE(p->activate(p, 48000.0, 1, Buffers::kFrames));
    KEEL_REQUIRE(p->start_processing(p));

    InputEvents in;
    OutputEvents out;
    WideBuffers wide;
    clap_process_t process{};
    process.steady_time = 0;
    process.frames_count = WideBuffers::kFrames;
    process.audio_inputs = &wide.in;
    process.audio_outputs = &wide.out;
    process.audio_inputs_count = 1;
    process.audio_outputs_count = 1;
    process.in_events = &in.list;
    process.out_events = &out.list;
    // A value no float can hold, so a path that forgot to narrow would show it.
    wide.inL[0] = 0.1;
    rig.host.mainThread = false;
    keel::testing::RealtimeProbe::reset();
    {
        // The scratch is allocated at activate, so converting must not allocate here.
        keel::testing::RealtimeProbe probe;
        KEEL_CHECK_EQ(p->process(p, &process), static_cast<clap_process_status>(CLAP_PROCESS_CONTINUE));
    }
    KEEL_CHECK_EQ(keel::testing::RealtimeProbe::violations(), 0u);
    rig.host.mainThread = true;

    // The same block in floats, through a plug-in of its own.
    Rig narrowRig;
    KEEL_REQUIRE(narrowRig.plugin != nullptr);
    const clap_plugin_t* q = narrowRig.plugin;
    KEEL_REQUIRE(q->activate(q, 48000.0, 1, Buffers::kFrames));
    KEEL_REQUIRE(q->start_processing(q));
    InputEvents in32;
    OutputEvents out32;
    Buffers narrow;
    narrow.inL[0] = 0.1f;
    clap_process_t process32{};
    process32.steady_time = 0;
    process32.frames_count = Buffers::kFrames;
    process32.audio_inputs = &narrow.in;
    process32.audio_outputs = &narrow.out;
    process32.audio_inputs_count = 1;
    process32.audio_outputs_count = 1;
    process32.in_events = &in32.list;
    process32.out_events = &out32.list;
    KEEL_CHECK_EQ(q->process(q, &process32), static_cast<clap_process_status>(CLAP_PROCESS_CONTINUE));

    for (uint32_t f = 0; f < Buffers::kFrames; ++f) {
        KEEL_CHECK_EQ(wide.outL[f], static_cast<double>(narrow.outL[f]));
        KEEL_CHECK_EQ(wide.outR[f], static_cast<double>(narrow.outR[f]));
    }
    // And the narrowing is real: 0.1 became a float before the gain touched it. This is the honest
    // limit of the feature - host compatibility, not double-precision arithmetic.
    KEEL_CHECK_EQ(wide.outL[0], static_cast<double>(static_cast<float>(0.1)));
    KEEL_CHECK(wide.outL[0] != 0.1);

    // A host may choose per port: doubles in, floats out. Nothing above depends on the two matching.
    WideBuffers mixedIn;
    Buffers mixedOut;
    clap_process_t mixed{};
    mixed.steady_time = 0;
    mixed.frames_count = Buffers::kFrames;
    mixed.audio_inputs = &mixedIn.in;
    mixed.audio_outputs = &mixedOut.out;
    mixed.audio_inputs_count = 1;
    mixed.audio_outputs_count = 1;
    InputEvents in2;
    OutputEvents out2;
    mixed.in_events = &in2.list;
    mixed.out_events = &out2.list;
    KEEL_CHECK_EQ(p->process(p, &mixed), static_cast<clap_process_status>(CLAP_PROCESS_CONTINUE));
    KEEL_CHECK_NEAR(mixedOut.outR[10], 0.5f, 1e-6f);
    KEEL_CHECK_NEAR(mixedOut.outL[10], 0.01f, 1e-6f);

    p->stop_processing(p);
    p->deactivate(p);
    q->stop_processing(q);
    q->deactivate(q);
}

// ---- the sidechain contract (ADR-0049) -----------------------------------------------------------

namespace {

using keel::processor::testing::SidechainModel;

/// A host driving a plug-in with a main input, a sidechain and one output. Every knob is something a
/// CLAP host may do: deactivate the port, pass no buffers for it, pass a null buffer table, or hand
/// the port doubles while the main path stays float.
struct SideBuffers {
    static constexpr uint32_t kFrames = 32;
    float mainL[kFrames], mainR[kFrames], sideL[kFrames], sideR[kFrames], outL[kFrames], outR[kFrames];
    double wideL[kFrames], wideR[kFrames];
    float* mainPtr[2] = {mainL, mainR};
    float* sidePtr[2] = {sideL, sideR};
    double* widePtr[2] = {wideL, wideR};
    float* outPtr[2] = {outL, outR};
    clap_audio_buffer_t inputs[2]{};
    clap_audio_buffer_t out{};

    SideBuffers() {
        for (uint32_t f = 0; f < kFrames; ++f) {
            mainL[f] = 0.25f;
            mainR[f] = 0.25f;
            sideL[f] = 1.0f;
            sideR[f] = 1.0f;
            wideL[f] = 4.0;
            wideR[f] = 4.0;
            outL[f] = outR[f] = -9.0f;
        }
        inputs[0].data32 = mainPtr;
        inputs[0].channel_count = 2;
        inputs[1].data32 = sidePtr;
        inputs[1].channel_count = 2;
        out.data32 = outPtr;
        out.channel_count = 2;
    }
};

clap_process_t sideProcess(SideBuffers& buffers, InputEvents& in, OutputEvents& out, uint32_t inputCount = 2) {
    clap_process_t process{};
    process.steady_time = 0;
    process.frames_count = SideBuffers::kFrames;
    process.audio_inputs = buffers.inputs;
    process.audio_outputs = &buffers.out;
    process.audio_inputs_count = inputCount;
    process.audio_outputs_count = 1;
    process.in_events = &in.list;
    process.out_events = &out.list;
    return process;
}

} // namespace

KEEL_TEST(clap_sidechain_port_is_optional_and_a_deactivated_one_reaches_the_model_as_silence) {
    ModelRig<SidechainModel> rig;
    KEEL_REQUIRE(rig.plugin != nullptr);
    const clap_plugin_t* p = rig.plugin;

    const auto* ports = ext<clap_plugin_audio_ports_t>(p, CLAP_EXT_AUDIO_PORTS);
    KEEL_REQUIRE(ports != nullptr);
    KEEL_CHECK_EQ(ports->count(p, true), 2u);
    clap_audio_port_info_t info{};
    KEEL_REQUIRE(ports->get(p, 1, true, &info));
    KEEL_CHECK(std::strcmp(info.name, "sidechain") == 0);   // the port's name is the BusSpec's
    KEEL_CHECK((info.flags & CLAP_AUDIO_PORT_IS_MAIN) == 0); // only the main bus carries that flag
    KEEL_CHECK(std::strcmp(info.port_type, CLAP_PORT_STEREO) == 0);
    KEEL_REQUIRE(ports->get(p, 0, true, &info));
    KEEL_CHECK((info.flags & CLAP_AUDIO_PORT_IS_MAIN) != 0);

    const auto* activation = ext<clap_plugin_audio_ports_activation_t>(p, CLAP_EXT_AUDIO_PORTS_ACTIVATION);
    KEEL_REQUIRE(activation != nullptr);
    KEEL_CHECK_FALSE(activation->can_activate_while_processing(p)); // activation belongs to the configure
    KEEL_CHECK_FALSE(activation->set_active(p, true, 0, false, 32)); // the main input is not optional
    KEEL_CHECK_FALSE(activation->set_active(p, true, 7, false, 32)); // no such port
    KEEL_REQUIRE(activation->set_active(p, true, 1, false, 32));

    SideBuffers buffers;
    InputEvents in;
    OutputEvents out;
    KEEL_REQUIRE(p->activate(p, 48000.0, 1, SideBuffers::kFrames));
    KEEL_REQUIRE(p->start_processing(p));
    KEEL_CHECK_FALSE(activation->set_active(p, true, 1, true, 32)); // not while active
    clap_process_t process = sideProcess(buffers, in, out);
    KEEL_CHECK_EQ(p->process(p, &process), static_cast<clap_process_status>(CLAP_PROCESS_CONTINUE));

    const SidechainModel* model = fc::instanceOf(p)->modelAs<SidechainModel>();
    KEEL_REQUIRE(model != nullptr);
    KEEL_CHECK_FALSE(model->seen().active);
    KEEL_CHECK_EQ(model->seen().channels, 2u);                  // silence at the configured width
    KEEL_CHECK(model->seen().constantMask == processor::allConstant(2));
    KEEL_CHECK_EQ(model->seen().absoluteSum, 0.0f);             // although the host kept feeding the port
    KEEL_CHECK_NEAR(buffers.outL[3], 0.25f, 1e-6f);

    // Re-activated between deactivate and activate, the sidechain reaches the model.
    p->stop_processing(p);
    p->deactivate(p);
    KEEL_REQUIRE(activation->set_active(p, true, 1, true, 32));
    KEEL_REQUIRE(p->activate(p, 48000.0, 1, SideBuffers::kFrames));
    KEEL_REQUIRE(p->start_processing(p));
    process = sideProcess(buffers, in, out);
    KEEL_CHECK_EQ(p->process(p, &process), static_cast<clap_process_status>(CLAP_PROCESS_CONTINUE));
    KEEL_CHECK(model->seen().active);
    KEEL_CHECK_NEAR(buffers.outL[3], 1.25f, 1e-6f); // 0.25 main + 1.0 sidechain
    p->stop_processing(p);
    p->deactivate(p);
}

KEEL_TEST(clap_sidechain_survives_a_host_that_passes_no_buffers_for_the_port) {
    ModelRig<SidechainModel> rig;
    KEEL_REQUIRE(rig.plugin != nullptr);
    const clap_plugin_t* p = rig.plugin;
    SideBuffers buffers;
    InputEvents in;
    OutputEvents out;
    KEEL_REQUIRE(p->activate(p, 48000.0, 1, SideBuffers::kFrames));
    KEEL_REQUIRE(p->start_processing(p));
    const SidechainModel* model = fc::instanceOf(p)->modelAs<SidechainModel>();
    KEEL_REQUIRE(model != nullptr);

    // One input port declared to the plug-in, although the spec has two.
    clap_process_t process = sideProcess(buffers, in, out, 1);
    KEEL_CHECK_EQ(p->process(p, &process), static_cast<clap_process_status>(CLAP_PROCESS_CONTINUE));
    KEEL_CHECK(model->seen().active); // the port was never deactivated: nothing is routed to it
    KEEL_CHECK_EQ(model->seen().channels, 2u);
    KEEL_CHECK_EQ(model->seen().absoluteSum, 0.0f);
    KEEL_CHECK_NEAR(buffers.outL[3], 0.25f, 1e-6f);

    // Both ports, but the sidechain's buffer table is null.
    buffers.inputs[1].data32 = nullptr;
    process = sideProcess(buffers, in, out);
    KEEL_CHECK_EQ(p->process(p, &process), static_cast<clap_process_status>(CLAP_PROCESS_CONTINUE));
    KEEL_CHECK_EQ(model->seen().channels, 2u);
    KEEL_CHECK_EQ(model->seen().absoluteSum, 0.0f);

    // One channel of two: the missing channel is silence, the supplied one arrives.
    buffers.inputs[1].data32 = buffers.sidePtr;
    buffers.inputs[1].channel_count = 1;
    process = sideProcess(buffers, in, out);
    KEEL_CHECK_EQ(p->process(p, &process), static_cast<clap_process_status>(CLAP_PROCESS_CONTINUE));
    KEEL_CHECK(model->seen().constantMask == processor::markConstant(0, 1));
    KEEL_CHECK_NEAR(buffers.outL[3], 1.25f, 1e-6f);
    KEEL_CHECK_NEAR(buffers.outR[3], 0.25f, 1e-6f);

    // A 64-bit sidechain beside a 32-bit main path: narrowed at the boundary like any other port.
    buffers.inputs[1].data32 = nullptr;
    buffers.inputs[1].data64 = buffers.widePtr;
    buffers.inputs[1].channel_count = 2;
    process = sideProcess(buffers, in, out);
    KEEL_CHECK_EQ(p->process(p, &process), static_cast<clap_process_status>(CLAP_PROCESS_CONTINUE));
    KEEL_CHECK_NEAR(buffers.outL[3], 4.25f, 1e-6f);
    p->stop_processing(p);
    p->deactivate(p);
}

namespace {

/// A model whose output never settles: it reports processor::kInfiniteTail.
class InfiniteTailModel : public GainModel {
public:
    [[nodiscard]] static const processor::Spec& spec() {
        static const processor::Spec kSpec = [] {
            processor::Spec s = GainModel::spec();
            s.id = "org.keel.test.infinite-tail";
            s.name = "Keel Infinite Tail Test";
            return s;
        }();
        return kSpec;
    }
    [[nodiscard]] base::Frames tail() const noexcept { return processor::kInfiniteTail; }
};

} // namespace

KEEL_TEST(clap_an_infinite_tail_is_translated_by_name) {
    // clap/ext/tail.h: any value of at least INT32_MAX means infinite. The adapter translates by
    // name, not by Frames and uint32_t happening to share a width (Bad Memory, 2026-09-19).
    static_assert(sizeof(base::Frames) == 4);
    static_assert(processor::kInfiniteTail >= static_cast<base::Frames>(0x7FFFFFFF)); // INT32_MAX
    ModelRig<InfiniteTailModel> rig;
    KEEL_REQUIRE(rig.plugin != nullptr);
    const clap_plugin_t* p = rig.plugin;
    KEEL_REQUIRE(p->activate(p, 48000.0, 1, Buffers::kFrames));
    const auto* tail = ext<clap_plugin_tail_t>(p, CLAP_EXT_TAIL);
    KEEL_REQUIRE(tail != nullptr);
    KEEL_CHECK(tail->get(p) >= 0x7FFFFFFFu);
    KEEL_CHECK_EQ(tail->get(p), 0xFFFFFFFFu);
    p->deactivate(p);
}
