#pragma once

// Test-only node kinds and helpers shared by the graph tests.

#include <keel/audio/buffer.hpp>
#include <keel/audio/ops.hpp>
#include <keel/graph/builtin_nodes.hpp>
#include <keel/graph/compiler.hpp>
#include <keel/graph/plan.hpp>

#include <cstdint>
#include <memory>
#include <vector>

namespace keel::graph::testing {

inline constexpr PortSpec kOutPort[] = {{"out", 0}};
inline constexpr PortSpec kInPort[] = {{"in", 0}};

/// A constant on every channel; "channels" config (default 2), "value" config (default 1).
class ConstNode final : public Node {
public:
    explicit ConstNode(const NodeConfig& config)
        : value_(static_cast<float>(config.value("value", 1.0))),
          port_{"out", static_cast<std::uint32_t>(config.value("channels", 2.0))},
          info_{"const", {}, std::span<const PortSpec>(&port_, 1), false} {}
    [[nodiscard]] const NodeInfo& info() const noexcept override { return info_; }
    [[nodiscard]] base::Status prepare(const NodeSetup&) override { return base::Status::success(); }
    void process(NodeContext& context) noexcept override { audio::fill(context.outputs[0], value_); }

private:
    float value_;
    PortSpec port_;
    NodeInfo info_;
};

/// A unit impulse at absolute position "at" (default 0) on every channel; "channels" config.
class ImpulseNode final : public Node {
public:
    explicit ImpulseNode(const NodeConfig& config)
        : at_(static_cast<base::SamplePosition>(config.value("at", 0.0))),
          port_{"out", static_cast<std::uint32_t>(config.value("channels", 1.0))},
          info_{"impulse", {}, std::span<const PortSpec>(&port_, 1), false} {}
    [[nodiscard]] const NodeInfo& info() const noexcept override { return info_; }
    [[nodiscard]] base::Status prepare(const NodeSetup&) override { return base::Status::success(); }
    void process(NodeContext& context) noexcept override {
        audio::clear(context.outputs[0]);
        const base::SamplePosition rel = at_ - context.position;
        if (rel >= 0 && rel < static_cast<base::SamplePosition>(context.frames)) {
            for (std::uint32_t c = 0; c < context.outputs[0].numChannels(); ++c) {
                context.outputs[0].data(c)[rel] = 1.0f;
            }
        }
    }

private:
    base::SamplePosition at_;
    PortSpec port_;
    NodeInfo info_;
};

/// In-place pass-through that records every call; the record vector is shared through a pointer
/// in the config ("records" holds the address as a double, test-only).
struct CallRecord {
    base::SamplePosition position;
    Frames frames;
    bool inPlace;
};

class RecorderNode final : public Node {
public:
    explicit RecorderNode(const NodeConfig& config)
        : records_(reinterpret_cast<std::vector<CallRecord>*>(static_cast<std::uintptr_t>(config.value("records", 0.0)))) {}
    [[nodiscard]] const NodeInfo& info() const noexcept override {
        static constexpr NodeInfo kInfo{"recorder", std::span<const PortSpec>(kInPort), std::span<const PortSpec>(kOutPort), true};
        return kInfo;
    }
    [[nodiscard]] base::Status prepare(const NodeSetup&) override { return base::Status::success(); }
    void process(NodeContext& context) noexcept override {
        const bool inPlace = context.outputs[0].data(0) == context.inputs[0].data(0);
        if (!inPlace) {
            audio::copy(context.outputs[0], context.inputs[0]);
        }
        if (records_ != nullptr) {
            records_->push_back(CallRecord{context.position, context.frames, inPlace}); // test-only allocation
        }
    }

private:
    std::vector<CallRecord>* records_;
};

inline std::unique_ptr<Node> makeConst(const NodeConfig& c) { return std::make_unique<ConstNode>(c); }
inline std::unique_ptr<Node> makeImpulse(const NodeConfig& c) { return std::make_unique<ImpulseNode>(c); }
inline std::unique_ptr<Node> makeRecorder(const NodeConfig& c) { return std::make_unique<RecorderNode>(c); }

inline NodeRegistry testRegistry() {
    NodeRegistry registry;
    registerBuiltinNodes(registry);
    registry.add("const", &makeConst);
    registry.add("impulse", &makeImpulse);
    registry.add("recorder", &makeRecorder);
    return registry;
}

inline NodeConfig valueConfig(const char* name, double value) {
    NodeConfig config;
    config.values[name] = value;
    return config;
}

/// Runs a plan over `frames` frames in blocks of `blockSizes` (cycled), with one stereo-or-N
/// input fed from `input` and one output collected into the returned buffer per output port.
struct Rig {
    base::NonRealtime nrt;
    std::vector<audio::Buffer<float>> inputs;
    std::vector<audio::Buffer<float>> outputs;

    Rig(const Plan& plan, Frames maxFrames) {
        for (const std::uint32_t channels : plan.inputChannels()) {
            inputs.emplace_back(nrt, channels, maxFrames);
        }
        for (const std::uint32_t channels : plan.outputChannels()) {
            outputs.emplace_back(nrt, channels, maxFrames);
        }
    }

    /// One block: `fill(port, channel, frame, absolutePosition)` supplies the input samples.
    template <class Fill>
    void run(Plan& plan, Frames frames, base::SamplePosition position, Fill&& fill, std::vector<std::vector<float>>& collected) {
        std::vector<audio::View<const float>> inViews;
        std::vector<audio::View<float>> outViews;
        for (std::size_t p = 0; p < inputs.size(); ++p) {
            audio::View<float> view = inputs[p].view();
            for (std::uint32_t c = 0; c < view.numChannels(); ++c) {
                for (Frames f = 0; f < frames; ++f) {
                    view.data(c)[f] = fill(static_cast<std::uint32_t>(p), c, position + static_cast<base::SamplePosition>(f));
                }
            }
            inViews.emplace_back(view.slice(0, frames));
        }
        for (audio::Buffer<float>& buffer : outputs) {
            audio::View<float> view = buffer.view().slice(0, frames);
            audio::fill(view, -99.0f); // a sentinel: every output frame must be written
            outViews.push_back(view);
        }
        ExecContext context;
        context.inputs = inViews;
        context.outputs = outViews;
        context.frames = frames;
        context.position = position;
        plan.execute(context);
        collected.resize(outputs.size());
        for (std::size_t p = 0; p < outputs.size(); ++p) {
            const audio::View<float> view = outputs[p].view();
            for (Frames f = 0; f < frames; ++f) {
                collected[p].push_back(view.data(0)[f]); // channel 0 of each output
            }
        }
    }
};

/// Renders `total` frames under the given block sizes (cycled) and returns channel 0 of every output.
template <class Fill>
std::vector<std::vector<float>> render(Plan& plan, Frames maxFrames, std::int64_t total, const std::vector<Frames>& blockSizes,
                                       Fill&& fill, base::SamplePosition start = 0) {
    Rig rig(plan, maxFrames);
    std::vector<std::vector<float>> collected;
    base::SamplePosition position = start;
    std::size_t index = 0;
    std::int64_t remaining = total;
    while (remaining > 0) {
        Frames frames = blockSizes[index++ % blockSizes.size()];
        if (static_cast<std::int64_t>(frames) > remaining) {
            frames = static_cast<Frames>(remaining);
        }
        rig.run(plan, frames, position, fill, collected);
        position += frames;
        remaining -= frames;
    }
    return collected;
}

inline Setup setupFor(const base::NonRealtime& nrt, Frames maxFrames, double sampleRate = 48000.0) {
    Setup setup;
    setup.sampleRate = sampleRate;
    setup.maxFrames = maxFrames;
    setup.nrt = &nrt;
    return setup;
}

} // namespace keel::graph::testing
