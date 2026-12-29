#include <keel/graph/builtin_nodes.hpp>

#include <keel/audio/ops.hpp>

#include <algorithm>
#include <cmath>
#include <memory>

namespace keel::graph {
namespace {

constexpr PortSpec kMonoIn[] = {{"in", 0}};
constexpr PortSpec kMonoOut[] = {{"out", 0}};

[[nodiscard]] std::uint32_t nextPowerOfTwo(std::uint64_t value) noexcept {
    std::uint64_t n = 16;
    while (n < value) {
        n <<= 1;
    }
    return static_cast<std::uint32_t>(n);
}

std::unique_ptr<Node> makeGain(const NodeConfig& config) { return std::make_unique<GainNode>(config); }
std::unique_ptr<Node> makeDelay(const NodeConfig& config) { return std::make_unique<DelayNode>(config, false); }
std::unique_ptr<Node> makeLatency(const NodeConfig& config) { return std::make_unique<DelayNode>(config, true); }
std::unique_ptr<Node> makeMeter(const NodeConfig& config) { return std::make_unique<MeterNode>(config); }
std::unique_ptr<Node> makeSum(const NodeConfig& config) { return std::make_unique<SumNode>(config); }
std::unique_ptr<Node> makePass(const NodeConfig& config) { return std::make_unique<PassNode>(config); }
std::unique_ptr<Node> makeShape(const NodeConfig& config) { return std::make_unique<ShapeNode>(config); }

} // namespace

void registerBuiltinNodes(NodeRegistry& registry) {
    registry.add("gain", &makeGain);
    registry.add("delay", &makeDelay);
    registry.add("latency", &makeLatency);
    registry.add("meter", &makeMeter);
    registry.add("sum", &makeSum);
    registry.add("pass", &makePass);
    registry.add("shape", &makeShape);
}

// ---- gain --------------------------------------------------------------------------------------

GainNode::GainNode(const NodeConfig& config)
    : gain_(static_cast<float>(config.value("gain", 1.0))), param_(config.param("gain", 0)), hasParam_(config.hasParam("gain")) {}

const NodeInfo& GainNode::info() const noexcept {
    static constexpr NodeInfo kInfo{"gain", std::span<const PortSpec>(kMonoIn), std::span<const PortSpec>(kMonoOut), true};
    return kInfo;
}

base::Status GainNode::prepare(const NodeSetup& setup) {
    lane_.assign(setup.maxFrames, gain_);
    return base::Status::success();
}

void GainNode::process(NodeContext& context) noexcept {
    const audio::View<const float> in = context.inputs[0];
    const audio::View<float> out = context.outputs[0];
    const Frames frames = context.frames;
    if (hasParam_) {
        context.lane(param_).render(std::span<float>(lane_.data(), frames));
        for (std::uint32_t c = 0; c < out.numChannels(); ++c) {
            const float* src = in.data(c);
            float* dst = out.data(c);
            for (Frames f = 0; f < frames; ++f) {
                dst[f] = src[f] * lane_[f];
            }
        }
        return;
    }
    if (out.data(0) != in.data(0)) {
        audio::copy(out, in);
    }
    audio::scale(out, gain_);
}

// ---- delay / latency ---------------------------------------------------------------------------

DelayState::DelayState(std::uint32_t channelCount, std::uint32_t ringCapacity)
    : data(static_cast<std::size_t>(channelCount) * ringCapacity, 0.0f), channels(channelCount), capacity(ringCapacity) {}

std::uint64_t DelayState::layoutKey() const noexcept {
    return (static_cast<std::uint64_t>(channels) << 32) | capacity;
}

void DelayState::reset() noexcept {
    std::fill(data.begin(), data.end(), 0.0f);
    head = 0;
}

DelayNode::DelayNode(const NodeConfig& config, bool reportsLatency)
    : delay_(static_cast<Frames>(std::max(0.0, config.value("frames", 0.0)))), reports_(reportsLatency) {}

const NodeInfo& DelayNode::info() const noexcept {
    static constexpr NodeInfo kDelay{"delay", std::span<const PortSpec>(kMonoIn), std::span<const PortSpec>(kMonoOut), true};
    static constexpr NodeInfo kLatency{"latency", std::span<const PortSpec>(kMonoIn), std::span<const PortSpec>(kMonoOut), true};
    return reports_ ? kLatency : kDelay;
}

base::Status DelayNode::prepare(const NodeSetup& setup) {
    const std::uint32_t channels = setup.inputChannels.empty() ? 1u : setup.inputChannels[0];
    const std::uint32_t capacity = nextPowerOfTwo(static_cast<std::uint64_t>(delay_) + setup.maxFrames + 1);
    state_ = std::make_unique<DelayState>(channels, capacity);
    return base::Status::success();
}

void DelayNode::process(NodeContext& context) noexcept {
    const audio::View<const float> in = context.inputs[0];
    const audio::View<float> out = context.outputs[0];
    const Frames frames = context.frames;
    if (delay_ == 0) {
        if (out.data(0) != in.data(0)) {
            audio::copy(out, in);
        }
        return;
    }
    DelayState& s = *state_;
    const std::uint64_t mask = s.capacity - 1;
    const std::uint64_t readStart = s.head + s.capacity - static_cast<std::uint64_t>(delay_);
    const std::uint32_t channels = std::min(s.channels, out.numChannels());
    for (std::uint32_t c = 0; c < channels; ++c) {
        float* data = s.data.data() + static_cast<std::size_t>(c) * s.capacity;
        const float* src = in.data(c);
        float* dst = out.data(c);
        for (Frames f = 0; f < frames; ++f) {
            const float delayed = data[(readStart + f) & mask];
            data[(s.head + f) & mask] = src[f];
            dst[f] = delayed;
        }
    }
    s.head += frames;
}

void DelayNode::reset() noexcept {
    if (state_ != nullptr) {
        state_->reset();
    }
}

// ---- meter -------------------------------------------------------------------------------------

MeterNode::MeterNode(const NodeConfig& config) { static_cast<void>(config); }

const NodeInfo& MeterNode::info() const noexcept {
    static constexpr NodeInfo kInfo{"meter", std::span<const PortSpec>(kMonoIn), std::span<const PortSpec>(kMonoOut), true};
    return kInfo;
}

base::Status MeterNode::prepare(const NodeSetup& setup) {
    static_cast<void>(setup);
    return base::Status::success();
}

void MeterNode::process(NodeContext& context) noexcept {
    const audio::View<const float> in = context.inputs[0];
    const audio::View<float> out = context.outputs[0];
    if (out.data(0) != in.data(0)) {
        audio::copy(out, in);
    }
    const std::uint32_t channels = std::min(in.numChannels(), kMaxChannels);
    for (std::uint32_t c = 0; c < channels; ++c) {
        const float* src = in.data(c);
        float peak = 0.0f;
        for (Frames f = 0; f < context.frames; ++f) {
            peak = std::fmax(peak, std::fabs(src[f]));
        }
        peaks_[c].store(peak, std::memory_order_relaxed);
    }
    blocks_.fetch_add(1, std::memory_order_relaxed);
}

// ---- pass --------------------------------------------------------------------------------------

PassNode::PassNode(const NodeConfig& config) { static_cast<void>(config); }

const NodeInfo& PassNode::info() const noexcept {
    static constexpr NodeInfo kInfo{"pass", std::span<const PortSpec>(kMonoIn), std::span<const PortSpec>(kMonoOut), true};
    return kInfo;
}

base::Status PassNode::prepare(const NodeSetup& setup) {
    static_cast<void>(setup);
    return base::Status::success();
}

void PassNode::process(NodeContext& context) noexcept {
    if (context.outputs[0].data(0) != context.inputs[0].data(0)) {
        audio::copy(context.outputs[0], context.inputs[0]);
    }
}

// ---- shape -------------------------------------------------------------------------------------

ShapeNode::ShapeNode(const NodeConfig& config) : drive_(static_cast<float>(std::max(0.0, config.value("drive", 2.0)))) {
    normalise_ = drive_ > 1e-3f ? 1.0f / std::tanh(drive_) : 1.0f;
}

const NodeInfo& ShapeNode::info() const noexcept {
    static constexpr NodeInfo kInfo{"shape", std::span<const PortSpec>(kMonoIn), std::span<const PortSpec>(kMonoOut), true};
    return kInfo;
}

base::Status ShapeNode::prepare(const NodeSetup& setup) {
    static_cast<void>(setup);
    return base::Status::success();
}

void ShapeNode::process(NodeContext& context) noexcept {
    const audio::View<const float> in = context.inputs[0];
    const audio::View<float> out = context.outputs[0];
    for (std::uint32_t c = 0; c < out.numChannels(); ++c) {
        const float* src = in.data(c);
        float* dst = out.data(c);
        for (Frames f = 0; f < context.frames; ++f) {
            dst[f] = drive_ > 1e-3f ? std::tanh(drive_ * src[f]) * normalise_ : src[f];
        }
    }
}

// ---- sum ---------------------------------------------------------------------------------------

SumNode::SumNode(const NodeConfig& config) {
    const auto count = static_cast<std::uint32_t>(std::max(1.0, std::min(64.0, config.value("inputs", 2.0))));
    static const char* const kNames[] = {"in0", "in1", "in2", "in3", "in4", "in5", "in6", "in7"};
    inputs_.resize(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        inputs_[i] = PortSpec{i < 8 ? kNames[i] : "in", 0};
    }
    info_ = NodeInfo{"sum", std::span<const PortSpec>(inputs_), std::span<const PortSpec>(kMonoOut), true};
}

const NodeInfo& SumNode::info() const noexcept { return info_; }

base::Status SumNode::prepare(const NodeSetup& setup) {
    static_cast<void>(setup);
    return base::Status::success();
}

void SumNode::process(NodeContext& context) noexcept {
    const audio::View<float> out = context.outputs[0];
    if (context.inputs.empty()) {
        audio::clear(out);
        return;
    }
    if (out.data(0) != context.inputs[0].data(0)) {
        audio::copy(out, context.inputs[0]);
    }
    for (std::size_t i = 1; i < context.inputs.size(); ++i) {
        audio::add(out, context.inputs[i]);
    }
}

} // namespace keel::graph
