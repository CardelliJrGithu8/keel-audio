#include <keel/processor/instance.hpp>

#include <keel/state/binary_codec.hpp>
#include <keel/state/json_codec.hpp>
#include <keel/state/preset.hpp>

#include <keel/audio/ops.hpp>
#include <keel/base/assert.hpp>
#include <keel/state/serializable.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace keel::processor {
namespace {

constexpr const char* kFormatKey = "format";
constexpr const char* kFormatId = "keel-instance";
constexpr const char* kFormatVersionKey = "formatVersion";
constexpr std::int64_t kFormatVersion = 1;
/// The engine version the state plays on (ADR-0054), written only above 1: a state without it plays on
/// 1, which is what every state saved before engine versions is, so a product that never declares a
/// second version saves the bytes it always did.
constexpr const char* kEngineVersionKey = "engineVersion";
constexpr const char* kParametersKey = "parameters";
constexpr const char* kContextKey = "context";
constexpr const char* kEditorKey = "editor";
constexpr const char* kEditorWidthKey = "width";
constexpr const char* kEditorHeightKey = "height";
constexpr const char* kEditorZoomKey = "zoom";
/// A stored editor dimension beyond this is not a size anybody gave a window.
constexpr double kEditorLimit = 1.0e5;
constexpr double kBypassRampSeconds = 0.01;

[[nodiscard]] std::uint32_t findMainBus(const Spec& spec, BusDirection direction) noexcept {
    for (std::size_t i = 0; i < spec.buses.size(); ++i) {
        if (spec.buses[i].direction == direction && spec.buses[i].kind == BusKind::Main) {
            return static_cast<std::uint32_t>(i);
        }
    }
    return BusSpec::kNoPair;
}

/// Position of spec bus `index` among the buses of its own direction: Block::inputs and
/// Block::outputs are indexed that way.
[[nodiscard]] std::uint32_t ordinalOf(const Spec& spec, std::uint32_t index) noexcept {
    if (index == BusSpec::kNoPair) {
        return BusSpec::kNoPair;
    }
    std::uint32_t ordinal = 0;
    for (std::uint32_t i = 0; i < index; ++i) {
        if (spec.buses[i].direction == spec.buses[index].direction) {
            ++ordinal;
        }
    }
    return ordinal;
}

/// Whether `frames` samples from `a` share memory with any channel of `outputs`. Addresses compare as
/// integers: the host's buffers are separate objects, and that is the question.
[[nodiscard]] bool sharesWithAnOutput(const float* a, std::span<const OutputBus> outputs, Frames frames) noexcept {
    const auto begin = reinterpret_cast<std::uintptr_t>(a);
    const std::uintptr_t bytes = std::uintptr_t{frames} * sizeof(float);
    for (const OutputBus& bus : outputs) {
        for (std::uint32_t c = 0; c < bus.audio.numChannels(); ++c) {
            const auto other = reinterpret_cast<std::uintptr_t>(bus.audio.data(c));
            if (begin < other + bytes && other < begin + bytes) {
                return true;
            }
        }
    }
    return false;
}

} // namespace

// ---- Construction ---------------------------------------------------------------------------------

params::Table Instance::augmentedTable(const Spec& spec) {
    params::Table::Builder builder;
    bool hasBypass = false;
    if (spec.parameters != nullptr) {
        const params::Table& source = *spec.parameters;
        for (std::uint32_t i = 0; i < source.size(); ++i) {
            const params::Spec& parameter = source.at(i);
            builder.group(source.groupName(parameter.group));
            builder.add(parameter);
            hasBypass = hasBypass || params::hasFlag(parameter, params::BypassParameter);
        }
    }
    if (!hasBypass) {
        builder.group("");
        builder.add(params::frameworkBypassSpec());
    }
    return builder.build();
}

Instance::Instance(const base::NonRealtime& nrt, HostLink& host, const Spec& spec, std::unique_ptr<ModelHolder> model)
    : spec_(&spec), host_(&host), model_(std::move(model)), table_(augmentedTable(spec)), store_(nrt, table_),
      pipeline_(store_), bridge_(store_, host), engine_(spec.engine.current) {
    KEEL_ASSERT(isValid(spec) && "Instance: the model's Spec is malformed");
    // A load may switch between the versions the build plays only if the model is told with the state.
    KEEL_ASSERT((spec.engine.oldest == spec.engine.current || model_->takesEngine()) &&
                "Instance: a product that plays more than one engine version needs load(tree, context, engine)");
    for (std::uint32_t i = 0; i < table_.size(); ++i) {
        if (params::hasFlag(table_.at(i), params::BypassParameter)) {
            bypassIndex_ = i;
            break;
        }
    }
    mainInput_ = findMainBus(spec, BusDirection::Input);
    mainOutput_ = findMainBus(spec, BusDirection::Output);
    mainInputOrdinal_ = ordinalOf(spec, mainInput_);
    mainOutputOrdinal_ = ordinalOf(spec, mainOutput_);
    model_->bindValues(store_); // ValueBindingModel: the store outlives the model (the destructor below)
}

Instance::~Instance() {
    // The model goes first, while the store, the bridge, the pipeline and the feeds are all alive.
    // Members die in the reverse of their declaration, which took the model last of all until
    // 2026-10-03: a model with Control work of its own (Model::serviceControl) may keep an object that
    // ends its gestures through the bridge when it is destroyed, and that reached a store already gone
    // (found by Virtual Theremin, whose camera driver is such an object).
    model_.reset();
}

// ---- Lifecycle -------------------------------------------------------------------------------------

base::Status Instance::configure(const Configure& configure) {
    if (lifecycle_ == Lifecycle::Active) {
        return base::baseError(base::BaseError::Busy, "Instance::configure: deactivate before reconfiguring");
    }
    if (!configure.isValid()) {
        return base::baseError(base::BaseError::InvalidArgument, "Instance::configure: malformed Configure");
    }
    if (configure.buses.size() != spec_->buses.size()) {
        return base::baseError(base::BaseError::InvalidArgument, "Instance::configure: bus count differs from the Spec");
    }
    for (std::size_t i = 0; i < configure.buses.size(); ++i) {
        if (!spec_->buses[i].supports(configure.buses[i].layout)) {
            return base::baseError(base::BaseError::Unsupported, "Instance::configure: a bus layout is not supported");
        }
    }
    const base::NonRealtime& nrt = *configure.nrt;
    busConfigs_.assign(configure.buses.begin(), configure.buses.end());
    configure_ = configure;
    configure_.buses = std::span<const BusConfig>(busConfigs_.data(), busConfigs_.size());
    configure_.link = &link_;
    configure_.engine = engine_;

    params::PipelineConfig pipelineConfig;
    pipelineConfig.sampleRate = configure.sampleRate;
    pipelineConfig.maxFrames = configure.maxFrames;
    pipelineConfig.controlInterval = spec_->controlInterval;
    KEEL_TRY(pipeline_.prepare(nrt, pipelineConfig));
    pipeline_.setExactRamps(spec_->engine.rampsExactly(engine_)); // the framework's own share of an engine version
    flushPoints_.assign(pipeline_.inbox().capacity(), params::AutomationPoint{});

    const base::Status configured = model_->configure(configure_);
    if (!configured.ok()) {
        lifecycle_ = Lifecycle::Created;
        return configured;
    }

    // The normalised inputs the model will see, and the silence that stands in for what a host
    // leaves out (ADR-0049). Sized here because process() may not allocate (RS-3).
    inputBuses_.clear();
    std::size_t inputChannels = 0;
    for (std::size_t i = 0; i < spec_->buses.size(); ++i) {
        if (spec_->buses[i].direction != BusDirection::Input) {
            continue;
        }
        InputBus bus;
        bus.layout = busConfigs_[i].layout;
        bus.active = busConfigs_[i].active;
        inputBuses_.push_back(bus);
        inputChannels += busConfigs_[i].layout.channelCount();
    }
    inputChannels_.assign(inputChannels, nullptr);
    inputSilence_ = audio::Buffer<float>(nrt, inputChannels == 0 ? 0u : 1u, configure.maxFrames);
    if (inputChannels != 0 && inputSilence_.view().numChannels() == 0) {
        lifecycle_ = Lifecycle::Created;
        return base::baseError(base::BaseError::OutOfMemory, "Instance::configure: the input silence buffer");
    }
    // A row for every input channel, since a host may share any of them with an output; only a model
    // that agreed to read its own writes (CapabilityInPlace) goes without.
    const bool separates = !spec_->has(CapabilityInPlace) && inputChannels != 0;
    separated_ = separates ? audio::Buffer<float>(nrt, static_cast<std::uint32_t>(inputChannels), configure.maxFrames)
                           : audio::Buffer<float>{};
    if (separates && separated_.numChannels() == 0) {
        lifecycle_ = Lifecycle::Created;
        return base::baseError(base::BaseError::OutOfMemory, "Instance::configure: the separated input buffer");
    }

    const double rampFrames = kBypassRampSeconds * configure.sampleRate;
    bypassRampFrames_ = rampFrames < 1.0 ? Frames{1} : static_cast<Frames>(rampFrames + 0.5);
    dryDelayFrames_ = model_->latency();
    hostLatency_ = dryDelayFrames_; // what the host reads after the activation that follows
    dryDelay_.clear();
    dryWrite_.clear();
    dryCopy_ = audio::Buffer<float>{};
    dryCopied_ = false;
    if (mainInput_ != BusSpec::kNoPair && mainOutput_ != BusSpec::kNoPair) {
        const std::uint32_t channels = busConfigs_[mainInput_].layout.channelCount();
        if (dryDelayFrames_ > 0) {
            dryDelay_.emplace_back(nrt, channels, dryDelayFrames_ + configure.maxFrames);
            dryWrite_.push_back(0);
        } else {
            dryCopy_ = audio::Buffer<float>(nrt, channels, configure.maxFrames);
        }
        const std::uint32_t held = dryDelayFrames_ > 0 ? dryDelay_[0].numChannels() : dryCopy_.numChannels();
        if (channels != 0 && held == 0) {
            lifecycle_ = Lifecycle::Created;
            return base::baseError(base::BaseError::OutOfMemory, "Instance::configure: the bypass's dry buffer");
        }
    }
    bypassMix_ = 0.0f;
    liveFilter_.configure(configure.sampleRate);
    lifecycle_ = Lifecycle::Configured;
    return base::Status::success();
}

namespace {

/// Whether `a` and `b` ask a model for the same allocations: everything configure() sizes for. The
/// token and the link are the caller's and the Instance's, not the model's sizes.
[[nodiscard]] bool sameConfiguration(const Configure& a, const Configure& b) noexcept {
    if (a.sampleRate != b.sampleRate || a.sampleFormat != b.sampleFormat || a.minFrames != b.minFrames ||
        a.maxFrames != b.maxFrames || a.mode != b.mode || a.buses.size() != b.buses.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.buses.size(); ++i) {
        if (!(a.buses[i].layout == b.buses[i].layout) || a.buses[i].active != b.buses[i].active) {
            return false;
        }
    }
    return true;
}

} // namespace

base::Status Instance::configureIfChanged(const Configure& configure) {
    if (lifecycle_ == Lifecycle::Active) {
        return base::baseError(base::BaseError::Busy, "Instance::configureIfChanged: deactivate before reconfiguring");
    }
    if (lifecycle_ == Lifecycle::Created || !sameConfiguration(configure, configure_) || model_->latency() != dryDelayFrames_) {
        return this->configure(configure);
    }
    // Nothing the model sized for moved: what it built stays, and what it was playing does not.
    reset();
    return base::Status::success();
}

void Instance::service() {
    const Frames reported = link_.take();
    if (reported == ModelLink::kNothing || reported == hostLatency_) {
        return;
    }
    hostLatency_ = reported;
    host_->latencyChanged(reported);
}

bool Instance::serviceRequested() const noexcept KEEL_RT { return link_.pending(); }

void Instance::serviceControl() { model_->serviceControl(bridge_); }

void Instance::fixLiveClock(const LiveClock& line) noexcept {
    fixedLine_ = line;
    liveFixed_ = true;
}

void Instance::unfixLiveClock() noexcept {
    liveFixed_ = false;
    liveFilter_.restart();
}

base::Status Instance::activate() {
    if (lifecycle_ == Lifecycle::Created) {
        return base::baseError(base::BaseError::NotPrepared, "Instance::activate: configure first");
    }
    if (lifecycle_ == Lifecycle::Active) {
        return base::Status::success();
    }
    pipeline_.reset();
    // A new stream: the live clock counts its frames from here, on a new line.
    streamFrame_ = 0;
    liveFilter_.restart();
    model_->activate();
    lifecycle_ = Lifecycle::Active;
    return base::Status::success();
}

void Instance::deactivate() {
    if (lifecycle_ != Lifecycle::Active) {
        return;
    }
    model_->deactivate();
    lifecycle_ = Lifecycle::Configured;
}

Frames Instance::latency() const noexcept {
    return lifecycle_ == Lifecycle::Created ? Frames{0} : model_->latency();
}

Frames Instance::tail() const noexcept {
    return lifecycle_ == Lifecycle::Created ? Frames{0} : model_->tail();
}

// ---- State -----------------------------------------------------------------------------------------

namespace {

/// The parameters a PRESET leaves alone, in both directions: those a product marks as session state
/// (params::NotInPresets), and the bypass, which is the host's and the player's and never a sound's -
/// loading a preset on a bypassed plug-in used to un-bypass it, because a preset that did not carry
/// the bypass reset it to its default (A Moment In Time read it from this file, 2026-09-23). A project
/// and a duplicate keep both like any other value, and so does an undo snapshot.
[[nodiscard]] std::uint32_t sessionOnly(StateContext context) noexcept {
    return context == StateContext::Preset ? static_cast<std::uint32_t>(params::NotInPresets | params::BypassParameter) : 0u;
}

/// The editor's size belongs to a session's window: a preset is a sound and carries none, and an undo
/// snapshot restores an edit, so undoing a preset load must not put back the size the window had
/// before it while the window stays as it is.
[[nodiscard]] bool carriesEditorSize(StateContext context) noexcept {
    return context == StateContext::Project || context == StateContext::Duplicate;
}

/// The engine version `in` plays on (ADR-0054), or why this build cannot play it. A state that names
/// none plays on 1.
[[nodiscard]] base::Result<std::uint32_t> storedEngine(const state::Tree& in, const EngineVersions& engines) noexcept {
    std::int64_t version = 1;
    if (const state::Value* stored = in.find(kEngineVersionKey)) {
        const std::int64_t* number = stored->asInt();
        if (number == nullptr || *number < 1) {
            return base::baseError(base::BaseError::Corrupt, "Instance::load: the engine version is not a version");
        }
        version = *number;
    }
    if (version > static_cast<std::int64_t>(engines.current)) {
        return base::baseError(base::BaseError::VersionTooNew,
                               "Instance::load: state made on a newer engine version than this build plays");
    }
    if (version < static_cast<std::int64_t>(engines.oldest)) {
        return base::baseError(base::BaseError::Unsupported,
                               "Instance::load: state made on an engine version this build no longer plays");
    }
    return static_cast<std::uint32_t>(version);
}

} // namespace

void Instance::save(state::Tree& out, StateContext context) const {
    out.set(kFormatKey, kFormatId);
    out.set(kFormatVersionKey, kFormatVersion);
    if (engine_ > 1) {
        out.set(kEngineVersionKey, static_cast<std::int64_t>(engine_));
    } else {
        out.erase(kEngineVersionKey); // a tree saved into again must not keep an older save's version
    }
    out.set(kContextKey, static_cast<std::int64_t>(context));
    state::Tree& parameters = out.child(kParametersKey);
    parameters.clear();
    store_.saveTo(parameters, sessionOnly(context));
    state::Tree& module = out.child(spec_->stateSchema.moduleId);
    module.clear();
    module.set(state::kVersionKey, static_cast<std::int64_t>(spec_->stateSchema.version));
    model_->save(module, context);
    const EditorState editor = editorState();
    if (carriesEditorSize(context) && editor.width > 0.0f && editor.height > 0.0f) {
        state::Tree& geometry = out.child(kEditorKey);
        geometry.clear();
        geometry.set(kEditorWidthKey, static_cast<double>(editor.width));
        geometry.set(kEditorHeightKey, static_cast<double>(editor.height));
        geometry.set(kEditorZoomKey, static_cast<double>(editor.zoom));
    }
}

Instance::EditorState Instance::editorState() const noexcept {
    return {editorWidth_.load(std::memory_order_relaxed), editorHeight_.load(std::memory_order_relaxed),
            editorZoom_.load(std::memory_order_relaxed)};
}

void Instance::setEditorState(const EditorState& editor) noexcept {
    editorWidth_.store(editor.width, std::memory_order_relaxed);
    editorHeight_.store(editor.height, std::memory_order_relaxed);
    editorZoom_.store(editor.zoom, std::memory_order_relaxed);
}

base::Status Instance::load(const state::Tree& in, StateContext context) { return loadState(in, context, nullptr); }

base::Status Instance::loadStep(const state::Tree& to, const state::Tree& from) {
    return loadState(to, StateContext::Undo, &from);
}

base::Status Instance::changeEngine(std::uint32_t version) {
    if (version == engine_) {
        return base::Status::success();
    }
    // The state as it is, and the same state on `version`: a step between the two moves no parameter,
    // since none differs, and hands the model its own state with the new version.
    state::Tree from;
    save(from, StateContext::Undo);
    state::Tree to = from;
    to.set(kEngineVersionKey, static_cast<std::int64_t>(version));
    return loadState(to, StateContext::Undo, &from);
}

namespace {

/// Fills in, in `parameters`, the defaults a state on `engine` was made under, for the parameters it does not
/// carry whose default a later version changed (Spec::engine.defaults). Returns whether anything was added.
bool fillEngineDefaults(const EngineVersions& versions, const params::Table& table, std::uint32_t engine,
                        state::Tree& parameters) {
    bool added = false;
    for (const EngineDefault& older : versions.defaults) {
        if (engine >= older.from || !table.indexOf(older.id).has_value() || parameters.has(older.id.view())) {
            continue;
        }
        parameters.set(older.id.view(), static_cast<double>(older.plain));
        added = true;
    }
    return added;
}

} // namespace

base::Status Instance::loadState(const state::Tree& in, StateContext context, const state::Tree* unchanged) {
    const std::string format = in.get<std::string>(kFormatKey, std::string());
    if (format != kFormatId) {
        return base::baseError(base::BaseError::Corrupt, "Instance::load: not a keel instance state");
    }
    if (in.get<std::int64_t>(kFormatVersionKey, 0) > kFormatVersion) {
        return base::baseError(base::BaseError::VersionTooNew,
                               "Instance::load: state written by a newer framework");
    }
    // The version belongs to the state, in every context (ADR-0054); one this build does not play is
    // refused here, before anything has changed.
    const base::Result<std::uint32_t> engine = storedEngine(in, spec_->engine);
    if (!engine.ok()) {
        return engine.status();
    }
    // Preflight on a copy before publishing any parameter edits. A future module version or
    // missing migration must not change the sound merely because its load was attempted.
    state::Tree module;
    if (const state::Tree* stored = in.findChild(spec_->stateSchema.moduleId)) {
        module = *stored;
        KEEL_TRY(state::migrateToSchema(migrations_, spec_->stateSchema, module));
    }
    // The parameters and Model::load land together or not at all (ADR-0027, amended 2026-09-24).
    // The batch stays open across Model::load: values() read on this thread shows the incoming values
    // (an open batch shows its pending values; a model reads them only through a handle its product
    // gave it), while the audio thread keeps the values it had
    // until the batch closes. A refusal cancels the batch, so the parameters, and what the audio
    // hears, stay where they were; nothing returns with the batch open.
    store_.beginBatch();
    store_.markLoad(); // Block::loads moves with these values, or not at all if the load is refused
    base::Status status = base::Status::success();
    if (const state::Tree* parameters = in.findChild(kParametersKey)) {
        params::ValueStore::LoadReport report;
        if (unchanged != nullptr) {
            // A step's two snapshots come from one instance, so each holds every parameter; one
            // without a parameter block has nothing to compare, and then every value is the step's.
            const state::Tree none;
            const state::Tree* other = unchanged->findChild(kParametersKey);
            status = store_.loadChanged(*parameters, other != nullptr ? *other : none, &report, sessionOnly(context));
        } else {
            state::Tree filled;
            const bool added = !spec_->engine.defaults.empty() &&
                               fillEngineDefaults(spec_->engine, table_, engine.value(), filled = *parameters);
            status = store_.loadFrom(added ? filled : *parameters, &report, sessionOnly(context));
        }
    } else {
        state::Tree filled;
        if (fillEngineDefaults(spec_->engine, table_, engine.value(), filled)) {
            params::ValueStore::LoadReport report;
            status = store_.loadFrom(filled, &report, sessionOnly(context)); // the rest take the table's defaults
        } else {
            store_.resetToDefaults(sessionOnly(context));
        }
    }
    if (status.ok()) {
        status = model_->load(module, context, engine.value());
    }
    if (!status.ok()) {
        store_.cancelBatch();
        return status;
    }
    store_.endBatch();
    engine_ = engine.value();
    configure_.engine = engine_;
    // With the state, as the model's own audio path takes its version: the next block ramps by this.
    pipeline_.setExactRamps(spec_->engine.rampsExactly(engine_));
    if (carriesEditorSize(context)) {
        if (const state::Tree* editor = in.findChild(kEditorKey)) {
            const double width = editor->get<double>(kEditorWidthKey, 0.0);
            const double height = editor->get<double>(kEditorHeightKey, 0.0);
            const double zoom = editor->get<double>(kEditorZoomKey, 1.0);
            const auto sane = [](double value) { return std::isfinite(value) && value > 0.0 && value < kEditorLimit; };
            // A size no window could have had is ignored rather than failing the load: the sound is
            // what the project needs back, and the editor then opens at its preferred size.
            if (sane(width) && sane(height) && sane(zoom)) {
                setEditorState({static_cast<float>(width), static_cast<float>(height), static_cast<float>(zoom)});
            }
        }
    }
    host_->requestParameterRescan(RescanValues);
    return base::Status::success();
}

// ---- Realtime --------------------------------------------------------------------------------------

void Instance::silence(Block& block) noexcept {
    for (OutputBus& bus : block.outputs) {
        if (bus.audio.numChannels() > 0) {
            audio::clear(bus.audio);
        }
        bus.constantMask = allConstant(bus.audio.numChannels());
    }
}

void Instance::normaliseInputs(Block& block) noexcept {
    if (inputBuses_.empty()) {
        block.inputs = {};
        return;
    }
    const float* const silence = inputSilence_.view().data(0);
    const std::span<const InputBus> supplied = block.inputs;
    std::size_t at = 0;
    for (std::size_t bus = 0; bus < inputBuses_.size(); ++bus) {
        InputBus& normalised = inputBuses_[bus];
        const std::uint32_t channels = normalised.layout.channelCount();
        const float** table = inputChannels_.data() + at;
        at += channels;
        std::uint32_t taken = 0;
        ConstantMask mask = 0;
        // A deactivated bus is silence whatever the host passed, so what the model reads follows the
        // configuration and not the block (rule 1).
        if (normalised.active && bus < supplied.size()) {
            const audio::View<const float>& view = supplied[bus].audio;
            const std::uint32_t available = view.numChannels() < channels ? view.numChannels() : channels;
            const float* const* hostChannels = view.channelPointers();
            const std::uint32_t offset = view.frameOffset();
            for (std::uint32_t c = 0; c < available; ++c) {
                const float* const channel = hostChannels[c];
                if (channel != nullptr) {
                    table[c] = channel + offset;
                    if (isConstant(supplied[bus].constantMask, c)) {
                        mask = markConstant(mask, c); // the host's hint, passed through
                    }
                } else {
                    table[c] = silence;
                    mask = markConstant(mask, c);
                }
            }
            taken = available;
        }
        for (std::uint32_t c = taken; c < channels; ++c) {
            table[c] = silence;
            mask = markConstant(mask, c);
        }
        normalised.audio = audio::View<const float>(table, channels, block.frames);
        normalised.constantMask = mask;
    }
    block.inputs = std::span<const InputBus>(inputBuses_.data(), inputBuses_.size());
    // A host may process in place - a VST3 host may whatever a plug-in declares - and a model that
    // never agreed to (CapabilityInPlace) would then read samples it had already overwritten. Such a
    // channel is read from a copy taken now. The views point into the table, so they follow it.
    if (separated_.numChannels() == 0) {
        return;
    }
    const audio::View<float> rows = separated_.view();
    for (std::size_t i = 0; i < inputChannels_.size(); ++i) {
        const float* const channel = inputChannels_[i];
        if (channel == silence || !sharesWithAnOutput(channel, block.outputs, block.frames)) {
            continue;
        }
        float* const row = rows.data(static_cast<std::uint32_t>(i));
        for (Frames f = 0; f < block.frames; ++f) {
            row[f] = channel[f];
        }
        inputChannels_[i] = row;
    }
}

ProcessStatus Instance::process(Block& block) noexcept {
    if (lifecycle_ != Lifecycle::Active) {
        silence(block);
        return ProcessStatus::Error;
    }
    KEEL_EXPECT(block.rt != nullptr);
    KEEL_EXPECT(block.frames <= configure_.maxFrames);
    if (block.frames > configure_.maxFrames) {
        // A block longer than the instance was configured for. The three adapters refuse one before it
        // gets here, and the check above reports it where checks are compiled in; in a Release build
        // that check is nothing, and until 2026-11-11 a fourth caller - a new format, a product hosting
        // an Instance, a test host - had its block copied into rows sized for maxFrames (normaliseInputs,
        // the bypass's dry copy) and handed to a model prepared for maxFrames: writes past the end on
        // the audio thread (found by reading). The pipeline has always clamped; this layer answers the
        // same fault the way it answers a block it cannot process: silence, and an error.
        silence(block);
        return ProcessStatus::Error;
    }
    normaliseInputs(block);
    block.params = &pipeline_;
    block.feeds = &feeds_;
    if (block.budgetNanos == 0 && configure_.sampleRate > 0.0) {
        block.budgetNanos = static_cast<std::uint64_t>(static_cast<double>(block.frames) * 1.0e9 / configure_.sampleRate);
    }
    block.loads = pipeline_.loads(); // the previous block's, until this block's render takes new values
    block.live = liveClockFor(block);
    model_->prepareBlock(block);
    if (model_->hasModulation()) {
        ModelHolder* holder = model_.get();
        params::Pipeline* pipeline = &pipeline_;
        auto onTick = [holder, pipeline](const params::Tick& tick) noexcept { holder->modulate(tick, pipeline->modulation()); };
        pipeline_.render(block.position, block.frames, params::Pipeline::TickCallback(onTick));
    } else {
        pipeline_.render(block.position, block.frames);
    }
    block.loads = pipeline_.loads(); // with the values the render took (Block::loads)
    // The bypass's dry signal is taken before the model writes. In place, the main input holds the
    // model's output once it has run, and until 2026-10-05 the dry was read there: bypass then
    // replayed the effect, unchanged with no latency and one latency late with one (COLLISION's and
    // Beef Up Down Low's measurements, 2026-10-04).
    const bool blends = bypassBlends(block);
    captureDry(block, blends);
    const ProcessStatus status = model_->process(block);
    applyBypass(block, blends);
    streamFrame_ += block.frames;
    // What the block did to the parameters goes to Control whatever the model answered: the render
    // consumed the host's points, and a value it applied must reach the controls bound to it. Until
    // 2026-10-03 nothing here published, so automation that reached a plug-in only through its audio
    // thread moved the store and never an editor: Chaos Engine's Dropdown showed family 0 while the
    // host had set family 2 (Codex's review of 2026-10-02). Data only: listeners hear it on Control,
    // in ValueStore::poll.
    pipeline_.publishSnapshot();
    return status;
}

const LiveClock* Instance::liveClockFor(const Block& block) noexcept {
    if (liveFixed_) {
        fixedLine_.frame = streamFrame_;
        return &fixedLine_;
    }
    // A block rendered offline or ahead of the play head is not heard when it runs: it gets no line,
    // and the next block heard live starts a new one (docs/adr/0053-live-clock.md).
    if (block.has(FlagOffline) || block.has(FlagPrefetch)) {
        liveFilter_.restart();
        return nullptr;
    }
    return &liveFilter_.update(streamFrame_, block.rt->startNanos());
}

bool Instance::bypassBlends(const Block& block) const noexcept {
    if (block.has(FlagHostBypass) || bypassMix_ > 0.0f) {
        return true;
    }
    const params::Lane lane = pipeline_.lane(bypassIndex_);
    return !(lane.isConstant() && lane.constantValue() < 0.5f);
}

void Instance::captureDry(const Block& block, bool blends) noexcept {
    dryCopied_ = false;
    const std::uint32_t inputBus = mainInputOrdinal_;
    const std::uint32_t outputBus = mainOutputOrdinal_;
    if (inputBus == BusSpec::kNoPair || inputBus >= block.inputs.size() || outputBus == BusSpec::kNoPair ||
        outputBus >= block.outputs.size()) {
        return;
    }
    const audio::View<const float> in = block.inputs[inputBus].audio;
    if (!dryDelay_.empty()) {
        // Fed whenever a latency exists, so engaging bypass has history to play. applyBypass reads it
        // and then moves the write position on.
        audio::View<float> ring = dryDelay_[0].view();
        const std::uint32_t size = ring.numFrames();
        const std::uint32_t channels = in.numChannels() < ring.numChannels() ? in.numChannels() : ring.numChannels();
        for (std::uint32_t c = 0; c < channels; ++c) {
            const float* src = in.data(c);
            float* dst = ring.data(c);
            std::uint32_t w = dryWrite_[0];
            for (Frames f = 0; f < block.frames; ++f) {
                dst[w] = src[f];
                w = (w + 1 == size) ? 0 : w + 1;
            }
        }
        return;
    }
    if (!blends || dryCopy_.numChannels() == 0) {
        return; // the common case: the bypass plays nothing this block, so nothing is kept
    }
    const audio::View<float> copy = dryCopy_.view();
    const std::uint32_t channels = in.numChannels() < copy.numChannels() ? in.numChannels() : copy.numChannels();
    for (std::uint32_t c = 0; c < channels; ++c) {
        const float* src = in.data(c);
        float* dst = copy.data(c);
        for (Frames f = 0; f < block.frames; ++f) {
            dst[f] = src[f];
        }
    }
    dryCopied_ = true;
}

void Instance::applyBypass(Block& block, bool blends) noexcept {
    const std::uint32_t inputBus = mainInputOrdinal_;
    const std::uint32_t outputBus = mainOutputOrdinal_;
    const bool haveDry = inputBus != BusSpec::kNoPair && inputBus < block.inputs.size() &&
                         outputBus != BusSpec::kNoPair && outputBus < block.outputs.size();
    const bool delayed = haveDry && !dryDelay_.empty();
    if (!blends) {
        if (delayed) {
            dryWrite_[0] = (dryWrite_[0] + block.frames) % dryDelay_[0].view().numFrames();
        }
        return; // the common case: nothing to blend
    }

    // The bypass state follows the lane per frame (it steps at control ticks), so the crossfade
    // starts at the same absolute frame whatever the block plan (RS-12b).
    const params::Lane bypassLane = pipeline_.lane(bypassIndex_);
    const bool hostBypass = block.has(FlagHostBypass);
    OutputBus* out = haveDry ? &block.outputs[outputBus] : (block.outputs.empty() ? nullptr : &block.outputs[0]);
    const bool wantAtEnd = hostBypass || bypassLane.last() >= 0.5f;
    if (out == nullptr) {
        bypassMix_ = wantAtEnd ? 1.0f : 0.0f;
        return;
    }
    const float step = 1.0f / static_cast<float>(bypassRampFrames_);
    const std::uint32_t outChannels = out->audio.numChannels();
    // The dry is what captureDry kept before the model ran: the ring, or this block's copy. Never the
    // input view, which in place holds the model's output by now.
    const std::uint32_t dryChannels = (delayed || dryCopied_) ? block.inputs[inputBus].audio.numChannels() : 0u;
    const std::uint32_t ringSize = delayed ? dryDelay_[0].view().numFrames() : 0u;

    bool dryThroughout = true; // every frame played the dry path alone
    for (std::uint32_t c = 0; c < outChannels; ++c) {
        float* dst = out->audio.data(c);
        const float* dry = (c < dryChannels && !delayed) ? dryCopy_.view().data(c) : nullptr;
        const float* ring = (c < dryChannels && delayed) ? dryDelay_[0].view().data(c) : nullptr;
        float mix = bypassMix_;
        for (Frames f = 0; f < block.frames; ++f) {
            const float target = (hostBypass || bypassLane.at(f) >= 0.5f) ? 1.0f : 0.0f;
            if (mix < target) {
                mix = mix + step > target ? target : mix + step;
            } else if (mix > target) {
                mix = mix - step < target ? target : mix - step;
            }
            dryThroughout = dryThroughout && mix >= 1.0f;
            float drySample = 0.0f;
            if (dry != nullptr) {
                drySample = dry[f];
            } else if (ring != nullptr) {
                const std::uint32_t index = (dryWrite_[0] + f + ringSize - dryDelayFrames_) % ringSize;
                drySample = ring[index];
            }
            dst[f] = mix >= 1.0f ? drySample : (mix <= 0.0f ? dst[f] : dst[f] + (drySample - dst[f]) * mix);
        }
        if (c + 1 == outChannels) {
            bypassMix_ = mix;
        }
    }
    if (outChannels == 0) {
        bypassMix_ = wantAtEnd ? 1.0f : 0.0f;
    }
    if (delayed) {
        dryWrite_[0] = (dryWrite_[0] + block.frames) % ringSize;
    }
    // What the host is told is constant must hold for what was written. The dry path alone, on every
    // frame: the input's own hint when the dry is the input as it arrived, nothing for a delayed dry
    // (the ring plays earlier samples), and silence past the dry channels. Anything blended with the
    // model's output: nothing is known constant. Until 2026-10-05 the input's hint was copied whenever
    // the ramp ENDED dry, so a ramp finishing inside the block, or a delayed dry that was not silent,
    // could be reported as one value for the whole block.
    if (outChannels > 0) {
        ConstantMask mask = 0;
        if (dryThroughout) {
            if (!delayed && dryChannels > 0) {
                mask = block.inputs[inputBus].constantMask;
            }
            for (std::uint32_t c = dryChannels; c < outChannels; ++c) {
                mask = markConstant(mask, c);
            }
        }
        out->constantMask = mask & allConstant(outChannels);
    }
}

void Instance::flush(const events::Stream& in, events::Stream& out) noexcept {
    if (lifecycle_ == Lifecycle::Created) {
        return;
    }
    // What the flush carries, kept before the pipeline applies and forgets it: the model is told every point,
    // the ones at a value the pipeline already held included (PointFlushingModel).
    const std::span<const params::AutomationPoint> carried = pipeline_.inbox().points();
    const std::size_t kept = std::min(carried.size(), flushPoints_.size());
    std::copy_n(carried.begin(), kept, flushPoints_.begin());
    pipeline_.flush();
    model_->flush(in, out, std::span<const params::AutomationPoint>(flushPoints_.data(), kept));
    // The values the flush applied, beside the finals and the block index of the last block: a flush
    // renders nothing, so it has no new finals to give and starts no block (Snapshot::block).
    pipeline_.publishSnapshot();
}

void Instance::reset() noexcept {
    if (lifecycle_ == Lifecycle::Created) {
        return;
    }
    pipeline_.reset();
    liveFilter_.restart(); // the stream goes on, on a new line: a reset is a discontinuity
    model_->reset();
    bypassMix_ = 0.0f;
    for (std::size_t i = 0; i < dryDelay_.size(); ++i) {
        dryDelay_[i].clear();
        dryWrite_[i] = 0;
    }
}

std::vector<std::byte> Instance::saveBytes(StateContext context) {
    if (model_->hasControlService()) {
        model_->serviceControl(bridge_); // what the model would store at its next tick is in this save
    }
    state::Tree tree;
    save(tree, context);
    bridge_.markClean();
    return state::binary::encode(tree);
}

base::Status Instance::loadBytes(std::span<const std::byte> data, StateContext context) {
    base::Result<state::Tree> tree = state::binary::looksLikeBinary(data)
        ? state::binary::decode(data)
        : state::json::decode(std::string_view(reinterpret_cast<const char*>(data.data()), data.size()));
    if (!tree.ok()) {
        return tree.status();
    }
    // A preset file (the keel-preset envelope: metadata plus the state as its module trees)
    // loads through the same call; the metadata is the preset library's business.
    if (tree.value().get<std::string>(kFormatKey, std::string()) == std::string(state::kPresetFormatId)) {
        base::Result<state::Preset> preset = state::presetFromTree(tree.value());
        if (!preset.ok()) {
            return preset.status();
        }
        const base::Status status = load(preset.value().modules, context);
        if (status.ok()) {
            bridge_.markClean();
        }
        return status;
    }
    const base::Status status = load(tree.value(), context);
    if (status.ok()) {
        bridge_.markClean();
    }
    return status;
}

} // namespace keel::processor
