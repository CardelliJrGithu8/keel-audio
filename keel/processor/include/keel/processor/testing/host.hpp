#pragma once

#include <keel/audio/buffer.hpp>
#include <keel/audio/ops.hpp>
#include <keel/base/roles.hpp>
#include <keel/events/stream.hpp>
#include <keel/events/transport.hpp>
#include <keel/processor/instance.hpp>
#include <keel/rt/scope.hpp>

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

// A minimal in-process host for tests, conformance suites and benchmarks: owns an Instance, one
// buffer per bus, the event streams and a realtime thread context, and runs blocks the way an
// adapter would (docs/ARCHITECTURE.md §6). Not an adapter: no format, no threads of its own.

namespace keel::processor::testing {

class Host {
public:
    /// `eventCapacity` sizes the input and output event streams: by default what a VST3 or CLAP host block
    /// brings (events::kBlockEventCapacity), which was 256 until 2026-10-06.
    Host(const base::NonRealtime& nrt, std::unique_ptr<Instance> instance,
         std::uint32_t eventCapacity = events::kBlockEventCapacity)
        : nrt_(&nrt), instance_(std::move(instance)), context_(nrt, rt::RealtimeThreadContext::Config{}),
          eventsIn_(nrt, eventCapacity), eventsOut_(nrt, eventCapacity) {}

    /// Configures every bus with `layout` when the bus supports it (its default otherwise), then
    /// activates. Buffers are sized for `maxFrames`.
    [[nodiscard]] base::Status configure(double sampleRate, Frames maxFrames,
                                         audio::ChannelLayout layout = audio::ChannelLayout::stereo(),
                                         RenderMode mode = RenderMode::Realtime) {
        return prepare(sampleRate, maxFrames, layout, mode, false);
    }

    /// What an adapter does on every activation: deactivate, Instance::configureIfChanged, activate.
    /// With the same arguments as the last call the model keeps its allocations and is reset.
    [[nodiscard]] base::Status reactivate(double sampleRate, Frames maxFrames,
                                          audio::ChannelLayout layout = audio::ChannelLayout::stereo(),
                                          RenderMode mode = RenderMode::Realtime) {
        return prepare(sampleRate, maxFrames, layout, mode, true);
    }

    [[nodiscard]] Instance& instance() noexcept { return *instance_; }
    [[nodiscard]] const Instance& instance() const noexcept { return *instance_; }
    [[nodiscard]] Frames maxFrames() const noexcept { return maxFrames_; }

    /// Whether the host activates a Spec bus, applied at the next configure(), as a real host's
    /// activation is (ADR-0049 rule 1). Buses start active.
    void setBusActive(std::size_t specIndex, bool active) {
        if (busActive_.size() < instance_->spec().buses.size()) {
            busActive_.resize(instance_->spec().buses.size(), 1u);
        }
        if (specIndex < busActive_.size()) {
            busActive_[specIndex] = active ? 1u : 0u;
        }
    }

    /// Whether the host processes in place, applied at the next configure(): an output bus then
    /// shares the buffer of the input bus it is paired with (BusSpec::pairedWith, which a CLAP host
    /// reads as in_place_pair), or, when it is the main output and has no pair, the main input's, as a
    /// VST3 host may share them whatever a plug-in declares. Only buses of the same width share. A
    /// block then reads its input from the buffer it writes its output to. Off by default.
    void setInPlace(bool inPlace) noexcept { inPlace_ = inPlace; }
    /// How many output buses share an input bus's buffer since the last configure().
    [[nodiscard]] std::size_t sharedOutputs() const noexcept {
        std::size_t shared = 0;
        for (const std::uint32_t input : sharedInput_) {
            shared += input != kNotShared ? 1u : 0u;
        }
        return shared;
    }

    [[nodiscard]] std::size_t inputBusCount() const noexcept { return inputs_.size(); }
    [[nodiscard]] std::size_t outputBusCount() const noexcept { return outputs_.size(); }

    /// The first input / output bus buffer (maxFrames long). In place, a shared output bus is its
    /// input bus's buffer.
    [[nodiscard]] audio::View<float> input(std::size_t bus = 0) noexcept { return inputs_[bus].view(); }
    [[nodiscard]] audio::View<float> output(std::size_t bus = 0) noexcept {
        const std::uint32_t shared = bus < sharedInput_.size() ? sharedInput_[bus] : kNotShared;
        return shared != kNotShared ? inputs_[shared].view() : outputs_[bus].view();
    }
    [[nodiscard]] events::Stream& eventsIn() noexcept { return eventsIn_; }
    [[nodiscard]] events::Stream& eventsOut() noexcept { return eventsOut_; }
    [[nodiscard]] rt::RealtimeThreadContext& threadContext() noexcept { return context_; }

    /// The constant-channel hint the host passes with input bus `bus` (Block's ConstantMask: CLAP's
    /// constant_mask, VST3's silence flags) from the next block on, until the next configure(). None
    /// by default.
    void setInputConstantMask(std::size_t bus, ConstantMask mask) noexcept {
        if (bus < inputBuses_.size()) {
            inputBuses_[bus].constantMask = mask;
        }
    }

    /// Workers handed to the instance with every block (null: none).
    void setWorkers(rt::WorkerSource* workers) noexcept { workers_ = workers; }
    /// The time budget handed to the instance with every block (0: the Instance derives it from the
    /// frames). A test whose subject is results gives it, and its pool's barrier, a value no
    /// scheduler delay reaches (docs/TESTING.md, executor suites under load).
    void setBudgetNanos(std::uint64_t nanos) noexcept { budgetNanos_ = nanos; }

    void pushAutomation(Frames frame, std::uint32_t param, float value,
                        params::PointKind kind = params::PointKind::Value) noexcept {
        static_cast<void>(instance_->automation().push(params::AutomationPoint{frame, param, value, kind, {}}));
    }

    /// Runs one block over the first `frames` of the buffers, inside a realtime scope. The input
    /// events are consumed (cleared) and the output events cleared before the call.
    [[nodiscard]] ProcessStatus process(Frames frames, base::SamplePosition position,
                                        std::uint32_t flags = FlagSteadyTime,
                                        const events::Transport* transport = nullptr) noexcept {
        for (std::size_t i = 0; i < inputBuses_.size(); ++i) {
            inputBuses_[i].audio = inputs_[i].constView().slice(0, frames);
        }
        for (std::size_t i = 0; i < outputBuses_.size(); ++i) {
            outputBuses_[i].audio = output(i).slice(0, frames);
            outputBuses_[i].constantMask = 0;
        }
        eventsOut_.clear();
        rt::RealtimeScope scope(context_);
        Block block;
        block.inputs = std::span<const InputBus>(inputBuses_.data(), inputBuses_.size());
        block.outputs = std::span<OutputBus>(outputBuses_.data(), outputBuses_.size());
        block.eventsIn = &eventsIn_;
        block.eventsOut = &eventsOut_;
        block.transport = transport;
        block.frames = frames;
        block.position = position;
        block.flags = flags;
        block.rt = &scope.token();
        block.workers = workers_;
        block.budgetNanos = budgetNanos_;
        const ProcessStatus status = instance_->process(block);
        lastOutputMask_ = outputBuses_.empty() ? 0 : outputBuses_[0].constantMask;
        eventsIn_.clear();
        return status;
    }

    [[nodiscard]] ConstantMask lastOutputMask() const noexcept { return lastOutputMask_; }

private:
    /// configure() and reactivate(): the buses and buffers, then the Instance's configure or
    /// configureIfChanged, then activation.
    [[nodiscard]] base::Status prepare(double sampleRate, Frames maxFrames, audio::ChannelLayout layout, RenderMode mode,
                                       bool ifChanged) {
        instance_->deactivate();
        const Spec& spec = instance_->spec();
        busConfigs_.clear();
        inputs_.clear();
        outputs_.clear();
        inputBuses_.clear();
        outputBuses_.clear();
        busActive_.resize(spec.buses.size(), 1u);
        for (std::size_t i = 0; i < spec.buses.size(); ++i) {
            const BusSpec& bus = spec.buses[i];
            const audio::ChannelLayout chosen = bus.supports(layout) ? layout : bus.defaultLayout();
            busConfigs_.push_back(BusConfig{chosen, busActive_[i] != 0u});
            if (bus.direction == BusDirection::Input) {
                inputs_.emplace_back(*nrt_, chosen.channelCount(), maxFrames);
            } else {
                outputs_.emplace_back(*nrt_, chosen.channelCount(), maxFrames);
            }
        }
        Configure configure;
        configure.sampleRate = sampleRate;
        configure.maxFrames = maxFrames;
        configure.buses = std::span<const BusConfig>(busConfigs_.data(), busConfigs_.size());
        configure.mode = mode;
        configure.nrt = nrt_;
        KEEL_TRY(ifChanged ? instance_->configureIfChanged(configure) : instance_->configure(configure));
        shareInPlace();
        std::size_t in = 0;
        std::size_t out = 0;
        for (std::size_t i = 0; i < spec.buses.size(); ++i) {
            if (spec.buses[i].direction == BusDirection::Input) {
                inputBuses_.push_back(InputBus{inputs_[in].constView(), 0, busConfigs_[i].layout, true});
                ++in;
            } else {
                outputBuses_.push_back(OutputBus{output(out), 0, busConfigs_[i].layout, true});
                ++out;
            }
        }
        maxFrames_ = maxFrames;
        return instance_->activate();
    }

    /// Which input bus's buffer each output bus shares (setInPlace), by position in its direction.
    void shareInPlace() {
        const Spec& spec = instance_->spec();
        std::vector<std::uint32_t> ordinal(spec.buses.size(), kNotShared);
        std::uint32_t mainInput = kNotShared;
        std::uint32_t inputs = 0;
        std::uint32_t outputs = 0;
        for (std::size_t i = 0; i < spec.buses.size(); ++i) {
            const bool input = spec.buses[i].direction == BusDirection::Input;
            ordinal[i] = input ? inputs++ : outputs++;
            if (input && spec.buses[i].kind == BusKind::Main && mainInput == kNotShared) {
                mainInput = static_cast<std::uint32_t>(i);
            }
        }
        sharedInput_.assign(outputs, kNotShared);
        if (!inPlace_) {
            return;
        }
        for (std::size_t i = 0; i < spec.buses.size(); ++i) {
            const BusSpec& bus = spec.buses[i];
            if (bus.direction != BusDirection::Output) {
                continue;
            }
            std::uint32_t partner = kNotShared;
            if (bus.pairedWith != BusSpec::kNoPair && bus.pairedWith < spec.buses.size() &&
                spec.buses[bus.pairedWith].direction == BusDirection::Input) {
                partner = bus.pairedWith;
            } else if (bus.kind == BusKind::Main) {
                partner = mainInput;
            }
            if (partner != kNotShared &&
                busConfigs_[partner].layout.channelCount() == busConfigs_[i].layout.channelCount()) {
                sharedInput_[ordinal[i]] = ordinal[partner];
            }
        }
    }

    const base::NonRealtime* nrt_;
    std::unique_ptr<Instance> instance_;
    rt::RealtimeThreadContext context_;
    events::Stream eventsIn_;
    events::Stream eventsOut_;
    std::vector<BusConfig> busConfigs_;
    std::vector<std::uint8_t> busActive_; ///< per Spec bus, what the host activates at the next configure
    std::vector<audio::Buffer<float>> inputs_;
    std::vector<audio::Buffer<float>> outputs_;
    std::vector<InputBus> inputBuses_;
    std::vector<OutputBus> outputBuses_;
    static constexpr std::uint32_t kNotShared = 0xFFFFFFFFu;
    bool inPlace_ = false;
    std::vector<std::uint32_t> sharedInput_; ///< per output bus: the input bus whose buffer it shares, or kNotShared
    Frames maxFrames_ = 0;
    ConstantMask lastOutputMask_ = 0;
    rt::WorkerSource* workers_ = nullptr;
    std::uint64_t budgetNanos_ = 0;
};

} // namespace keel::processor::testing
