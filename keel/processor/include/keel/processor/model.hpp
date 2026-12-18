#pragma once

#include <keel/base/result.hpp>
#include <keel/base/types.hpp>
#include <keel/events/stream.hpp>
#include <keel/params/automation_inbox.hpp>
#include <keel/params/value_store.hpp>
#include <keel/processor/block.hpp>
#include <keel/processor/configure.hpp>
#include <keel/processor/spec.hpp>
#include <keel/processor/state_context.hpp>
#include <keel/state/tree.hpp>

#include <concepts>
#include <cstdint>
#include <span>

// What a product type provides to be hosted (docs/ARCHITECTURE.md §4 `processor`). A Model is a
// plain type, not a base class: the Instance wraps it and adapters never see it. Lifecycle:
//
//   configure(Configure)  Control, NonRealtime: allocate everything realtime paths need (RS-3).
//                         The adapters run it again only when something it sized for changed
//                         (Instance::configureIfChanged): a host that deactivates and reactivates
//                         with the same rate, bounds, mode and buses gets reset() instead, so what
//                         configure() built - a learned memory, a loaded table - survives. A model
//                         must still survive a configure() that does run, with a larger maxFrames,
//                         say: whatever it must keep, it carries across its own reallocation.
//                         Configure::link is its way to report what changes later (model_link.hpp).
//   activate()            Control: arm; from here on process() may be called
//   process(Block)        Realtime: the block contract of block.hpp
//   flush(in, out)        either role, active or not: events without audio (parameter traffic has
//                         already been applied to the pipeline by the Instance)
//   reset()               Realtime-safe: clear signal state, keep allocations
//   deactivate()          Control
//   save / load           Control, with the state context; parameters are handled by the Instance,
//                         and so is the engine version, which a model whose product plays more than
//                         one is handed with the state it loads (EngineVersionedModel, ADR-0054)
//   latency / tail        Control, constant between configure() calls, except that a model may
//                         change its latency by reporting it through Configure::link
//                         (ModelLink::latencyChanged, from either role); latency() answers the new
//                         value from then on, and the host's restart brings a configure sized for
//                         it. A tail of kInfiniteTail means the output never settles
//
// ModelBase supplies no-op defaults for everything except spec(), configure() and process().
//
// A REFUSAL FROM configure() IS THE PRODUCT REFUSING TO LOAD. Hosts ask for configurations no
// musician would choose - the VST3 validator's Process Format test ends its sweep on 1234.5678 Hz -
// and several Keel units rightly refuse some of what they are handed: dsp::LookaheadLimiter a rate
// outside 8 kHz to 768 kHz, spectral::Stft a window pair it cannot reconstruct. A model that passes
// such a refusal straight back fails to load wherever a host asks for it, and no ordinary rate or
// setting shows it: EARTHQUAKE did exactly that with its limiter (45 of 47 validator tests, fixed on
// 2026-09-23), and Velocity Magnet found the same shape in its own configure the same day. Decide
// what the product does without the unit in that configuration - bypass it, run unprotected and say
// so - and refuse only what the product itself cannot run.

namespace keel::processor {

class ControlBridge;

/// The tail a model reports when its output never settles: a freeze, a memory that keeps playing,
/// a reverb with no decay. Every adapter translates it by name into its format's own value (VST3
/// `kInfiniteTail`, CLAP's "at least INT32_MAX"), so a product returns this and never a format's
/// constant. Any other value is a tail in frames. Named at Bad Memory's request (2026-09-19): they
/// had been returning `~Frames{0}` on the strength of both adapters happening to pass it through.
inline constexpr Frames kInfiniteTail = ~Frames{0};

namespace detail {

/// The two ways a model takes its state: with the context alone, or also with the engine version that
/// state plays on (EngineVersionedModel).
template <class M>
concept LoadsState = requires(M& model, const state::Tree& tree, StateContext context) {
    { model.load(tree, context) } -> std::same_as<base::Status>;
};
template <class M>
concept LoadsStateOnEngine = requires(M& model, const state::Tree& tree, StateContext context, std::uint32_t engine) {
    { model.load(tree, context, engine) } -> std::same_as<base::Status>;
};

/// The two ways a model takes a flush: with its events alone, or also with the parameter points it carried
/// (PointFlushingModel). A model that writes the second form hides ModelBase's first, which is why either
/// is enough.
template <class M>
concept FlushesEvents = requires(M& model, const events::Stream& in, events::Stream& out) {
    { model.flush(in, out) } -> std::same_as<void>;
};
template <class M>
concept FlushesPoints = requires(M& model, const events::Stream& in, events::Stream& out,
                                 std::span<const params::AutomationPoint> points) {
    { model.flush(in, out, points) } -> std::same_as<void>;
};

} // namespace detail

template <class M>
concept Model = requires(M& model, const M& constModel, const Configure& configure, Block& block,
                         const events::Stream& in, events::Stream& out, state::Tree& tree, StateContext context) {
    { M::spec() } -> std::convertible_to<const Spec&>;
    { model.configure(configure) } -> std::same_as<base::Status>;
    { model.activate() } -> std::same_as<void>;
    { model.deactivate() } -> std::same_as<void>;
    { model.reset() } -> std::same_as<void>;
    { model.process(block) } -> std::same_as<ProcessStatus>;
    requires detail::FlushesEvents<M> || detail::FlushesPoints<M>;
    { constModel.save(tree, context) } -> std::same_as<void>;
    requires detail::LoadsState<M> || detail::LoadsStateOnEngine<M>;
    { constModel.latency() } -> std::convertible_to<Frames>;
    { constModel.tail() } -> std::convertible_to<Frames>;
};

/// A Model whose product plays more than one engine version (Spec::engine, ADR-0054) takes its state
/// with `load(const state::Tree&, StateContext, std::uint32_t engine)`, which the Model concept accepts
/// in place of the two-argument form; the Instance calls it when the model has it. `engine` is the
/// version that state plays on, read from the state itself, 1 when it names none, and always one the
/// build plays: the Instance refuses any other before the model sees the state. The model hands the
/// version to its audio path together with the state, so both land at one block boundary: no block
/// plays the new state on the old version or the old state on the new one, and no host restart is
/// needed. So that a switch allocates nothing, one configure() makes every version from
/// Spec::engine.oldest to .current playable; Configure::engine says which one to start on. A version
/// whose latency differs reports it through Configure::link. A refusal leaves the state and the
/// version as they were.
template <class M>
concept EngineVersionedModel = Model<M> && detail::LoadsStateOnEngine<M>;

/// A Model may also expose `modulate(const params::Tick&, params::ModulationInput&)`: the Instance
/// calls it at every control tick, before the parameters are evaluated for that tick, so that a
/// product's modulation engine (`mod::Runtime`) writes into the pipeline (docs/MODULATION.md).
template <class M>
concept ModulatingModel = Model<M> && requires(M& model, const params::Tick& tick, params::ModulationInput& input) {
    { model.modulate(tick, input) } -> std::same_as<void>;
};

/// A Model may also expose `prepareBlock(Block&)`: the Instance calls it before the parameter
/// pipeline renders the block, with the block's events already in place, so that a product can
/// allocate voices and gate per-voice modulation for the notes starting in this block before the
/// control ticks evaluate them (docs/MODULATION.md §4).
template <class M>
concept BlockPreparingModel = Model<M> && requires(M& model, Block& block) {
    { model.prepareBlock(block) } -> std::same_as<void>;
};

/// A Model may also expose `serviceControl(ControlBridge&)`: Control work of its own that must not
/// wait for an editor, such as a camera or a network controller moving the model's parameters
/// through the bridge (Virtual Theremin's ask, its KEEL_AUDIT.md §5.5, 2026-10-03). Every adapter
/// runs it on the host's main thread about thirty times a second, whether an editor is open or not
/// and in every lifecycle state, with the instance's control mutex held (Instance::serviceControl),
/// and then sends the edits it made to the host. The period is not a promise: a model that needs
/// the time reads base::monotonicNanos itself, which the Control role may do. It must not ask the
/// host for anything a host may answer from inside the call - a restart, above all - since the
/// mutex is held; a latency goes through Configure::link as always. The bridge it is given outlives
/// the model: an Instance destroys its model before anything else of its own, so an object the model
/// keeps may still end its gestures through the bridge from its destructor.
template <class M>
concept ControlServicingModel = Model<M> && requires(M& model, ControlBridge& bridge) {
    { model.serviceControl(bridge) } -> std::same_as<void>;
};

/// A Model may also expose `bindValues(const params::ValueStore&)`: the Instance calls it once, right
/// after the model is made, with the store of the model's own parameters. The store outlives the model.
/// Read it from the Control role only. Its worth is in Model::load: the Instance opens a batch before it
/// hands the model its tree and keeps it open across the call, so `values.get(i)` there answers the value
/// the state being loaded brings, which the audio side has not seen yet (Chaos Engine's ask of 2026-11-13:
/// a learned axis's first read could be the load's value). A model had no way to reach the store before.
template <class M>
concept ValueBindingModel = Model<M> && requires(M& model, const params::ValueStore& values) {
    { model.bindValues(values) } -> std::same_as<void>;
};

/// A Model may also take its flush with the points the flush carried:
/// `flush(const events::Stream& in, events::Stream& out, std::span<const params::AutomationPoint> points)`.
/// The Instance applies a flush's parameter traffic to the pipeline before the model's flush runs and the
/// pipeline then forgets it, so a model saw only what moved a value; a point at the value the pipeline
/// already held left no trace (Chaos Engine's ask of 2026-11-13: a controller hand-over must know the host
/// spoke). With this form the model gets every point the flush applied, in arrival order. Either role,
/// realtime-safe: the span is the Instance's own storage, sized at configure, valid during the call.
template <class M>
concept PointFlushingModel = Model<M> && detail::FlushesPoints<M>;

/// Defaults for the optional parts of the contract. Derive and override what the product needs.
class ModelBase {
public:
    void activate() noexcept {}
    void deactivate() noexcept {}
    void reset() noexcept {}
    void flush(const events::Stream& in, events::Stream& out) noexcept {
        static_cast<void>(in);
        static_cast<void>(out);
    }
    void save(state::Tree& tree, StateContext context) const {
        static_cast<void>(tree);
        static_cast<void>(context);
    }
    [[nodiscard]] base::Status load(const state::Tree& tree, StateContext context) {
        static_cast<void>(tree);
        static_cast<void>(context);
        return base::Status::success();
    }
    [[nodiscard]] Frames latency() const noexcept { return 0; }
    [[nodiscard]] Frames tail() const noexcept { return 0; }
};

} // namespace keel::processor
