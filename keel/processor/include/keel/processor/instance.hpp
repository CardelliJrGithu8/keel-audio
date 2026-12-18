#pragma once

#include <keel/audio/buffer.hpp>
#include <keel/base/mutex.hpp>
#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/base/types.hpp>
#include <keel/params/pipeline.hpp>
#include <keel/params/table.hpp>
#include <keel/params/value_store.hpp>
#include <keel/processor/block.hpp>
#include <keel/processor/configure.hpp>
#include <keel/processor/control_bridge.hpp>
#include <keel/processor/feeds.hpp>
#include <keel/processor/host_link.hpp>
#include <keel/processor/model.hpp>
#include <keel/processor/model_link.hpp>
#include <keel/processor/spec.hpp>
#include <keel/processor/state_context.hpp>
#include <keel/state/migrations.hpp>
#include <keel/state/tree.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <optional>
#include <vector>

// The type-erased runtime wrapper adapters and hosts use (docs/ARCHITECTURE.md §4, §5, §6). An
// Instance owns a product Model, the parameter store and pipeline built from the model's table
// (with the framework bypass parameter added when the product has none), the framework-run
// bypass crossfade, and the state envelope. It publishes the pipeline's snapshot to Control after
// every block and every flush (ADR-0007), so no product and no adapter publishes one. It enforces
// the lifecycle
//
//   configure → activate → (process | flush)* → deactivate
//
// and serialises every non-realtime entry point behind one mutex (docs/REALTIME_SAFETY.md RS-14)
// that realtime code never touches.
//
// Roles:
//   Control   create, configure, configureIfChanged, activate, deactivate, service, serviceControl,
//             save, load, engine(), changeEngine, values(), migrations(), host()
//   Realtime  automation(), process, reset
//   Either    flush (parameter and event traffic without audio), serviceRequested

namespace keel::processor {

class Instance {
public:
    enum class Lifecycle : std::uint8_t { Created, Configured, Active };

    /// Builds an Instance around a model constructed from `args`. Allocates; Control role.
    template <Model M, class... Args>
    [[nodiscard]] static std::unique_ptr<Instance> create(const base::NonRealtime& nrt, HostLink& host, Args&&... args) {
        std::unique_ptr<Holder<M>> holder(new Holder<M>(std::forward<Args>(args)...));
        return std::unique_ptr<Instance>(new Instance(nrt, host, M::spec(), std::move(holder)));
    }

    ~Instance();
    Instance(const Instance&) = delete;
    Instance& operator=(const Instance&) = delete;

    [[nodiscard]] const Spec& spec() const noexcept { return *spec_; }

    /// The model, when the instance was created from exactly `M`; null otherwise. Control role:
    /// the product's own control code reaches its model here (adapters never do).
    template <Model M>
    [[nodiscard]] M* modelAs() noexcept {
        return model_->typeKey() == &Holder<M>::kKey ? &static_cast<Holder<M>*>(model_.get())->model : nullptr;
    }
    template <Model M>
    [[nodiscard]] const M* modelAs() const noexcept {
        return model_->typeKey() == &Holder<M>::kKey ? &static_cast<const Holder<M>*>(model_.get())->model : nullptr;
    }

    /// The table the pipeline runs: the product's, plus the bypass parameter when it had none.
    [[nodiscard]] const params::Table& parameters() const noexcept { return table_; }
    [[nodiscard]] std::uint32_t bypassParameter() const noexcept { return bypassIndex_; }
    [[nodiscard]] Lifecycle lifecycle() const noexcept { return lifecycle_; }
    [[nodiscard]] bool isActive() const noexcept { return lifecycle_ == Lifecycle::Active; }
    [[nodiscard]] bool isConfigured() const noexcept { return lifecycle_ != Lifecycle::Created; }

    // ---- Control role ----------------------------------------------------------------------

    /// Allocates for `configure` and hands it to the model. Fails (and leaves the instance
    /// unconfigured) when the configure is malformed, its bus count differs from the spec's, or the
    /// model refuses it. Not allowed while active.
    [[nodiscard]] base::Status configure(const Configure& configure);
    /// What an adapter calls on every activation, before activate(). It runs configure() when the
    /// instance was never configured, when anything a model sizes for differs from the last
    /// configure - rate, sample format, block bounds, render mode, a bus layout or activation - or
    /// when the model's latency no longer matches the one it was configured with. Otherwise it keeps
    /// the model's allocations and clears its signal state (reset()). A host deactivates and
    /// reactivates around a device change or a restart with nothing changed, and a model that keeps
    /// state in what configure() allocates lost it every time: Bad Memory's learned memory went from
    /// 277 + 277 frames to none (their measurement, 2026-09-24). Not allowed while active.
    [[nodiscard]] base::Status configureIfChanged(const Configure& configure);
    [[nodiscard]] base::Status activate();
    void deactivate();

    [[nodiscard]] Frames latency() const noexcept;
    [[nodiscard]] Frames tail() const noexcept;

    /// Control work that must run on the host's main thread and must not wait for an editor: a
    /// latency the model reported through Configure::link reaches the host here, once, through
    /// HostLink::latencyChanged (whose adapter then asks for the restart that reconfigures). Adapters
    /// call it from their main-thread callback whenever serviceRequested() said so, and may call it
    /// more often; it does nothing when nothing is waiting. Control role, on the host's main thread,
    /// and NOT under controlMutex(): it calls the host, and a host may answer a restart at once,
    /// from inside the call, by deactivating and reactivating the plug-in, which takes that mutex.
    void service();
    /// Either role, realtime-safe: whether service() has work waiting. An adapter checks it after
    /// process() or flush() to ask its host for a main-thread callback.
    [[nodiscard]] bool serviceRequested() const noexcept KEEL_RT;
    /// The model's own Control work, Model::serviceControl (model.hpp), when it has any; nothing
    /// otherwise. Adapters call it about thirty times a second on the host's main thread, editor open
    /// or not, in any lifecycle state, and send the edits it made to the host afterwards. Control
    /// role, WITH controlMutex() held - the caller takes it, as for every other Control entry point.
    void serviceControl();
    /// Whether the model has Control work of its own. An adapter whose format gives it no periodic
    /// main-thread callback asks its host for one only then.
    [[nodiscard]] bool servicesControl() const noexcept { return model_->hasControlService(); }

    /// The state envelope: parameters under "parameters", the model's tree under its schema id
    /// with its version key (state::saveModule), the context under "context", and the engine version
    /// the state plays on under "engineVersion" when it is above 1 (ADR-0054).
    void save(state::Tree& out, StateContext context) const;
    /// Loads what save() wrote: parameters as one batch (missing keys take defaults), the model
    /// tree after migration to the current schema version. Envelope/schema/migration rejection
    /// leaves parameters and model untouched. After that the batch stays open across Model::load:
    /// code that reads values() on this thread meanwhile sees the incoming values, and the audio
    /// thread receives them only when Model::load returns success (ADR-0027, amended 2026-09-24).
    /// A model has no handle to its Instance: its Model::load sees them only through one its product
    /// handed it after create() (modelAs). A refusal from
    /// Model::load cancels the batch, so the parameters and what the audio hears stay as they were
    /// (ValueStore::cancelBatch); whatever the model itself changed before refusing, an edit it
    /// sent the host through values().set() included, is the product's to undo. Asks the host to
    /// rescan values only on success.
    ///
    /// The state plays on the engine version it was saved with, in every context, a preset's
    /// included; a state that names none was saved before its product had versions and plays on 1
    /// (ADR-0054). A version the build does not play is refused before anything changes: one newer
    /// than Spec::engine.current with VersionTooNew, one older than .oldest with Unsupported.
    [[nodiscard]] base::Status load(const state::Tree& in, StateContext context);
    /// Takes a History step back or forward (docs/UNDO.md §3): load(`to`, StateContext::Undo), except
    /// that a parameter `from` holds at the same value is left where it is now, because the step did
    /// not change it - a bypass or automation the host set since the step stays where the host put
    /// it. `to` and `from` are the step's two snapshots, the one to go to and the one to leave.
    [[nodiscard]] base::Status loadStep(const state::Tree& to, const state::Tree& from);

    /// The engine version the state the instance holds plays on (Spec::engine, ADR-0054): the
    /// current one until something is loaded, then the loaded state's. Control role.
    [[nodiscard]] std::uint32_t engine() const noexcept { return engine_; }
    /// Plays the instance's own state on `version`, which a person asks for: moving a sound to the
    /// current engine, or back. It reloads that state on `version` in the Undo context, so the model
    /// keeps whatever the state leaves out and no parameter moves, and it is refused as load() refuses
    /// a version the build does not play. A product brackets it in a History::edit, as it does a
    /// preset load, to make it one step to undo. Control role, under controlMutex().
    [[nodiscard]] base::Status changeEngine(std::uint32_t version);

    /// The state envelope as bytes for hosts and files: the binary codec of save(). Marks the
    /// bridge clean. A model with Control work of its own (Model::serviceControl) is serviced first, so a
    /// save never writes what the model would have stored at its next tick - a MIDI Learn's pin made
    /// within a tick of a host's save (Chaos Engine's ask of 2026-11-13). Control role, under
    /// controlMutex(), as every adapter's state save already is; the edits that service makes reach
    /// the host at the next tick, as any tick's do.
    [[nodiscard]] std::vector<std::byte> saveBytes(StateContext context);
    /// Loads bytes from saveBytes() or a JSON preset (detected); then load()'s contract.
    [[nodiscard]] base::Status loadBytes(std::span<const std::byte> data, StateContext context);

    /// The size a person gave the product's editor (docs/adr/0047-resizable-editors.md): its layout
    /// in device-independent pixels and its magnification. save() writes it in the Project and
    /// Duplicate contexts - a preset is a sound, not a window - and a load in those contexts restores
    /// it, so a project reopens its editors at the size they were left. A width or height of zero
    /// means nothing was recorded, and the editor opens at its preferred size.
    struct EditorState {
        float width = 0.0f;
        float height = 0.0f;
        float zoom = 1.0f;
    };
    /// Any thread: an adapter records the size from the editor's thread while a host may save from
    /// another. A save racing an update can read a mix of both; the editor's policy holds whatever it
    /// restores to its limits.
    [[nodiscard]] EditorState editorState() const noexcept;
    void setEditorState(const EditorState& editor) noexcept;
    /// Control-side parameter API (edits, gestures, listeners, format, parse).
    [[nodiscard]] params::ValueStore& values() noexcept { return store_; }
    [[nodiscard]] const params::ValueStore& values() const noexcept { return store_; }
    /// The bridge editors and adapters use (edits with gestures, the edits waiting for the host,
    /// polling, dirty state); fronts values().
    [[nodiscard]] ControlBridge& bridge() noexcept { return bridge_; }
    /// Feeds the model and the adapter publish into; the editor reads them.
    [[nodiscard]] Feeds& feeds() noexcept { return feeds_; }
    /// Migration steps for the model's state tree; register at start-up.
    [[nodiscard]] state::Migrations& migrations() noexcept { return migrations_; }
    [[nodiscard]] HostLink& host() noexcept { return *host_; }
    /// The mutex that serialises non-realtime entry points (RS-14); adapters lock it around
    /// Control and Foreign calls that reach the instance.
    [[nodiscard]] base::Mutex& controlMutex() noexcept { return mutex_; }
    [[nodiscard]] const Configure& configuration() const noexcept { return configure_; }

    /// For tests and offline harnesses: from the next block on, every block's Block::live is `line`
    /// whatever the block's flags, with only its `frame` following the stream. The anchor never moves,
    /// so a position computed in any block is the same one, which the filtered line of a live host
    /// cannot promise: a stream placed by it renders bit-identically under every block plan
    /// (docs/adr/0053-live-clock.md). unfixLiveClock() gives the filtered line back, from a new epoch.
    /// Control role, and never while another thread may be in process(): a harness calls it between the
    /// blocks it renders itself.
    void fixLiveClock(const LiveClock& line) noexcept;
    void unfixLiveClock() noexcept;

    // ---- Realtime role ---------------------------------------------------------------------

    /// Host parameter and modulation points for the coming block or flush; fill before calling.
    [[nodiscard]] params::AutomationInbox& automation() noexcept { return pipeline_.inbox(); }
    [[nodiscard]] params::Pipeline& pipeline() noexcept { return pipeline_; }

    /// One block: applies the parameter pipeline, runs the model, applies the framework bypass
    /// crossfade, sets `block.params` and `block.live` (the live clock: null unless the block is
    /// processed live), and then publishes the pipeline's snapshot for Control
    /// (params::Pipeline::publishSnapshot) whatever the model answered, so a host value that reached the
    /// plug-in only here moves an open editor's controls at its next poll (ADR-0007, amended
    /// 2026-10-03). A zero-frame block is a flush (params::Pipeline::render) and publishes like one.
    /// Silence and Error when not active, and then nothing is rendered or published. Precondition:
    /// `block` carries the buses configured, `frames` within the configured bounds, and a Realtime
    /// token.
    ///
    /// The host may process in place: an input channel may share its samples with an output channel.
    /// A model without CapabilityInPlace never sees that - such a channel is copied before the model
    /// runs, so the model reads what the host passed and not what it has written itself - and the
    /// bypass takes its dry signal before the model runs, whatever the model declares. Until
    /// 2026-10-05 neither held: in place, bypass replayed the model's own output (Beef Up Down Low and
    /// COLLISION, 2026-10-04), and a VST3 host that shares buffers handed any model the aliasing.
    [[nodiscard]] ProcessStatus process(Block& block) noexcept;

    /// Parameter and event traffic without audio, in either role and in any lifecycle state
    /// after configure(): automation points apply immediately, the model may emit events, and the
    /// pipeline's snapshot is published with the values applied beside the last block's finals and
    /// index - no tick runs and no block starts. Nothing at all before configure(). An adapter calls it
    /// only where it could not be running process() at the same time: the snapshot has one writer.
    /// A model that takes them (PointFlushingModel) is handed every point the flush applied.
    void flush(const events::Stream& in, events::Stream& out) noexcept;

    /// Clears signal state and snaps parameters to their values; keeps allocations.
    void reset() noexcept;

    /// True while the bypass crossfade or the bypassed state is in force.
    [[nodiscard]] bool bypassed() const noexcept { return bypassMix_ > 0.0f; }

private:
    struct ModelHolder {
        virtual ~ModelHolder() = default;
        virtual base::Status configure(const Configure& configure) = 0;
        virtual void activate() = 0;
        virtual void deactivate() = 0;
        virtual void reset() noexcept = 0;
        virtual ProcessStatus process(Block& block) noexcept = 0;
        virtual void flush(const events::Stream& in, events::Stream& out, std::span<const params::AutomationPoint> points) noexcept = 0;
        virtual void bindValues(const params::ValueStore& values) = 0;
        virtual void save(state::Tree& tree, StateContext context) const = 0;
        /// Model::load, with the engine version the state plays on for a model that takes it.
        virtual base::Status load(const state::Tree& tree, StateContext context, std::uint32_t engine) = 0;
        virtual bool takesEngine() const noexcept = 0;
        virtual Frames latency() const noexcept = 0;
        virtual Frames tail() const noexcept = 0;
        virtual const void* typeKey() const noexcept = 0;
        virtual bool hasModulation() const noexcept = 0;
        virtual void modulate(const params::Tick& tick, params::ModulationInput& input) noexcept = 0;
        virtual void prepareBlock(Block& block) noexcept = 0;
        virtual bool hasControlService() const noexcept = 0;
        virtual void serviceControl(ControlBridge& bridge) = 0;
    };

    template <class M>
    struct Holder final : ModelHolder {
        static constexpr char kKey = 0; ///< one address per model type: the key behind modelAs()

        template <class... Args>
        explicit Holder(Args&&... args) : model(std::forward<Args>(args)...) {}
        const void* typeKey() const noexcept override { return &kKey; }
        base::Status configure(const Configure& configure) override { return model.configure(configure); }
        void activate() override { model.activate(); }
        void deactivate() override { model.deactivate(); }
        void reset() noexcept override { model.reset(); }
        ProcessStatus process(Block& block) noexcept override { return model.process(block); }
        void flush(const events::Stream& in, events::Stream& out, std::span<const params::AutomationPoint> points) noexcept override {
            if constexpr (PointFlushingModel<M>) {
                model.flush(in, out, points);
            } else {
                static_cast<void>(points);
                model.flush(in, out);
            }
        }
        void bindValues(const params::ValueStore& values) override {
            if constexpr (ValueBindingModel<M>) {
                model.bindValues(values);
            } else {
                static_cast<void>(values);
            }
        }
        void save(state::Tree& tree, StateContext context) const override { model.save(tree, context); }
        base::Status load(const state::Tree& tree, StateContext context, std::uint32_t engine) override {
            if constexpr (EngineVersionedModel<M>) {
                return model.load(tree, context, engine);
            } else {
                static_cast<void>(engine);
                return model.load(tree, context);
            }
        }
        bool takesEngine() const noexcept override { return EngineVersionedModel<M>; }
        Frames latency() const noexcept override { return static_cast<Frames>(model.latency()); }
        Frames tail() const noexcept override { return static_cast<Frames>(model.tail()); }
        void prepareBlock(Block& block) noexcept override {
            if constexpr (BlockPreparingModel<M>) {
                model.prepareBlock(block);
            } else {
                static_cast<void>(block);
            }
        }
        bool hasControlService() const noexcept override { return ControlServicingModel<M>; }
        void serviceControl(ControlBridge& bridge) override {
            if constexpr (ControlServicingModel<M>) {
                model.serviceControl(bridge);
            } else {
                static_cast<void>(bridge);
            }
        }
        bool hasModulation() const noexcept override { return ModulatingModel<M>; }
        void modulate(const params::Tick& tick, params::ModulationInput& input) noexcept override {
            if constexpr (ModulatingModel<M>) {
                model.modulate(tick, input);
            } else {
                static_cast<void>(tick);
                static_cast<void>(input);
            }
        }
        M model;
    };

    Instance(const base::NonRealtime& nrt, HostLink& host, const Spec& spec, std::unique_ptr<ModelHolder> model);

    static params::Table augmentedTable(const Spec& spec);
    /// load() and loadStep(): `unchanged` is the step's other snapshot, or null for a plain load.
    [[nodiscard]] base::Status loadState(const state::Tree& in, StateContext context, const state::Tree* unchanged);
    void silence(Block& block) noexcept;
    /// What Block::live is for `block`: the fixed line, the filtered one, or null.
    [[nodiscard]] const LiveClock* liveClockFor(const Block& block) noexcept;
    /// Rewrites block.inputs as the model's contract (ADR-0049): one bus per configured input, at
    /// its configured width, with everything the host left out replaced by the instance's silence,
    /// and - for a model without CapabilityInPlace - every channel that shares samples with an
    /// output copied into separated_ first.
    void normaliseInputs(Block& block) noexcept;
    /// Whether the bypass touches this block: engaged, ramping, or asked for by the lane or the host.
    /// Decided before the model runs and from nothing the model writes.
    [[nodiscard]] bool bypassBlends(const Block& block) const noexcept;
    /// The dry main input as it arrived, kept before the model writes: into the delay ring when the
    /// model has latency (always, so engaging bypass has history to play), otherwise into dryCopy_
    /// when `blends`.
    void captureDry(const Block& block, bool blends) noexcept;
    void applyBypass(Block& block, bool blends) noexcept;

    const Spec* spec_;
    HostLink* host_;
    std::unique_ptr<ModelHolder> model_;
    params::Table table_;
    std::uint32_t bypassIndex_ = 0;
    params::ValueStore store_;
    params::Pipeline pipeline_;
    ControlBridge bridge_;
    Feeds feeds_;
    state::Migrations migrations_;
    base::Mutex mutex_;
    Lifecycle lifecycle_ = Lifecycle::Created;
    Configure configure_{};
    std::uint32_t engine_ = 1; ///< the engine version the held state plays on (ADR-0054)
    /// The points a flush applied, kept for the model's flush (PointFlushingModel): sized to the inbox's
    /// capacity at configure, so a flush copies into it and never allocates.
    std::vector<params::AutomationPoint> flushPoints_;
    std::vector<BusConfig> busConfigs_;
    ModelLink link_;          ///< what the model reports after configure (Configure::link)
    Frames hostLatency_ = 0;  ///< the latency the host was last given: configured or reported

    // The live clock (docs/adr/0053-live-clock.md): the stream the line counts in, the filter that draws
    // it through the blocks' start times, and the line a harness fixed instead.
    std::uint64_t streamFrame_ = 0; ///< frames processed since activation
    LiveClockFilter liveFilter_;
    LiveClock fixedLine_{};
    bool liveFixed_ = false;

    // The normalised input buses the model sees (ADR-0049), sized at configure: one InputBus per
    // configured input bus, one channel-pointer table entry per configured input channel, and one
    // zero channel every silent channel points at.
    std::vector<InputBus> inputBuses_;
    std::vector<const float*> inputChannels_;
    audio::Buffer<float> inputSilence_;
    /// One row per configured input channel, for a model without CapabilityInPlace: where a channel
    /// that shares samples with an output is copied before the model runs. Empty otherwise.
    audio::Buffer<float> separated_;

    // Framework bypass: the dry main input, delayed by the model's latency, crossfaded with the
    // model's main output over bypassRampFrames_. The dry is taken before the model runs (captureDry).
    std::vector<audio::Buffer<float>> dryDelay_;   ///< one ring per main input bus channel set
    std::vector<std::uint32_t> dryWrite_;          ///< write position per ring
    audio::Buffer<float> dryCopy_;                 ///< the main input as it arrived, with no latency
    bool dryCopied_ = false;                       ///< dryCopy_ holds this block's main input
    Frames dryDelayFrames_ = 0;
    Frames bypassRampFrames_ = 0;
    float bypassMix_ = 0.0f;                       ///< 0 = processed, 1 = dry

    // The editor's size (EditorState), written from the editor's thread and read by a save.
    std::atomic<float> editorWidth_{0.0f};
    std::atomic<float> editorHeight_{0.0f};
    std::atomic<float> editorZoom_{1.0f};
    std::uint32_t mainInput_ = BusSpec::kNoPair;        ///< spec index of the main input bus
    std::uint32_t mainOutput_ = BusSpec::kNoPair;       ///< spec index of the main output bus
    std::uint32_t mainInputOrdinal_ = BusSpec::kNoPair;  ///< its position in Block::inputs
    std::uint32_t mainOutputOrdinal_ = BusSpec::kNoPair; ///< its position in Block::outputs
};

} // namespace keel::processor
