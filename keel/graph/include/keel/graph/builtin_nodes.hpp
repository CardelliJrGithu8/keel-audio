#pragma once

#include <keel/graph/node.hpp>

#include <atomic>
#include <cstdint>
#include <vector>

// Built-in node kinds (docs/ARCHITECTURE.md §4 `graph`), registered by registerBuiltinNodes():
//   "gain"     one input, one output, in place; multiplies by the "gain" parameter lane (bound
//              through NodeConfig::params) or by the "gain" config value (default 1).
//   "delay"    one input, one output; integer delay of "frames" config frames, state carried
//              across plans; reports no latency (an effect delay).
//   "latency"  like "delay" but reports its delay as latency (a look-ahead stage), so the
//              compiler compensates parallel paths.
//   "meter"    one input, one output, in place pass-through; publishes the block peak per channel
//              (up to 8) for the Control side to poll.
//   "sum"      N inputs ("inputs" config, default 2), one output; explicit summing point with the
//              same shape on every port.
//   "pass"     one input, one output, in place; does nothing when the compiler let it run in place
//              and copies otherwise. The per-node overhead benchmark and a placeholder for edits.
//   "shape"    one input, one output, in place; y = tanh(drive x) / tanh(drive) with the "drive"
//              config value (default 2), the nonlinearity behind the oversampling tests.
// Fan-in without a node is implicit: the compiler sums connections that meet at one input.

namespace keel::graph {

void registerBuiltinNodes(NodeRegistry& registry);

class GainNode final : public Node {
public:
    explicit GainNode(const NodeConfig& config);
    [[nodiscard]] const NodeInfo& info() const noexcept override;
    [[nodiscard]] base::Status prepare(const NodeSetup& setup) override;
    void process(NodeContext& context) noexcept override;

private:
    float gain_ = 1.0f;
    std::uint32_t param_ = 0;
    bool hasParam_ = false;
    std::vector<float> lane_;
};

/// Integer delay memory shared by "delay" and "latency".
class DelayState final : public StateBlock {
public:
    DelayState(std::uint32_t channels, std::uint32_t capacity);
    [[nodiscard]] std::uint64_t layoutKey() const noexcept override;
    void reset() noexcept override;

    std::vector<float> data;
    std::uint32_t channels = 0;
    std::uint32_t capacity = 0; ///< power of two
    std::uint64_t head = 0;
};

class DelayNode final : public StatefulNode<DelayState> {
public:
    DelayNode(const NodeConfig& config, bool reportsLatency);
    [[nodiscard]] const NodeInfo& info() const noexcept override;
    [[nodiscard]] base::Status prepare(const NodeSetup& setup) override;
    void process(NodeContext& context) noexcept override;
    void reset() noexcept override;
    [[nodiscard]] Frames latency() const noexcept override { return reports_ ? delay_ : Frames{0}; }
    [[nodiscard]] Frames delayFrames() const noexcept { return delay_; }

private:
    Frames delay_ = 0;
    bool reports_ = false;
};

class MeterNode final : public Node {
public:
    static constexpr std::uint32_t kMaxChannels = 8;

    explicit MeterNode(const NodeConfig& config);
    [[nodiscard]] const NodeInfo& info() const noexcept override;
    [[nodiscard]] base::Status prepare(const NodeSetup& setup) override;
    void process(NodeContext& context) noexcept override;

    /// Peak of the last block on `channel` (Control side; relaxed atomics).
    [[nodiscard]] float peak(std::uint32_t channel) const noexcept {
        return channel < kMaxChannels ? peaks_[channel].load(std::memory_order_relaxed) : 0.0f;
    }
    [[nodiscard]] std::uint64_t blocks() const noexcept { return blocks_.load(std::memory_order_relaxed); }

private:
    std::atomic<float> peaks_[kMaxChannels]{};
    std::atomic<std::uint64_t> blocks_{0};
};

class PassNode final : public Node {
public:
    explicit PassNode(const NodeConfig& config);
    [[nodiscard]] const NodeInfo& info() const noexcept override;
    [[nodiscard]] base::Status prepare(const NodeSetup& setup) override;
    void process(NodeContext& context) noexcept override;
};

class ShapeNode final : public Node {
public:
    explicit ShapeNode(const NodeConfig& config);
    [[nodiscard]] const NodeInfo& info() const noexcept override;
    [[nodiscard]] base::Status prepare(const NodeSetup& setup) override;
    void process(NodeContext& context) noexcept override;

private:
    float drive_ = 2.0f;
    float normalise_ = 1.0f;
};

class SumNode final : public Node {
public:
    explicit SumNode(const NodeConfig& config);
    [[nodiscard]] const NodeInfo& info() const noexcept override;
    [[nodiscard]] base::Status prepare(const NodeSetup& setup) override;
    void process(NodeContext& context) noexcept override;

private:
    std::vector<PortSpec> inputs_;
    NodeInfo info_{};
};

} // namespace keel::graph
