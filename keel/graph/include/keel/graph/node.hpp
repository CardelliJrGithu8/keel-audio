#pragma once

#include <keel/audio/view.hpp>
#include <keel/base/platform.hpp>
#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/base/types.hpp>
#include <keel/params/lane.hpp>
#include <keel/params/pipeline.hpp>
#include <keel/rt/realtime.hpp>

#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string>

// What a node is (docs/ARCHITECTURE.md §8, ADR-0008). A node is an object the compiler creates
// from a NodeKind factory for one plan, prepares once with a NonRealtime token, and then calls
// on the realtime thread through process(). Nodes never see the graph: they get views of their
// input and output ports, the frame count and absolute position, and the product's parameter
// lanes through the pipeline. Signal state that must survive a plan swap (delay memory, filter
// integrators) lives in a separately owned StateBlock: at adoption the new plan takes the old
// node's block by pointer swap after a layout check (RS-16), so nothing is copied on the audio
// thread and the compiler never reads a running plan.

namespace keel::graph {

using Frames = base::Frames;

/// Where a node's parameter lanes come from: the product's pipeline for the outer plan, a
/// substitute inside oversample groups.
class LaneSource {
public:
    virtual ~LaneSource() = default;
    [[nodiscard]] virtual params::Lane lane(std::uint32_t param, Frames frames) const noexcept = 0;
};

/// The pipeline's lanes (a constant 0 lane without a pipeline).
class PipelineLanes final : public LaneSource {
public:
    explicit PipelineLanes(const params::Pipeline* pipeline) noexcept : pipeline_(pipeline) {}
    [[nodiscard]] params::Lane lane(std::uint32_t param, Frames frames) const noexcept override {
        return pipeline_ != nullptr ? pipeline_->lane(param) : params::Lane::constant(0.0f, frames);
    }

private:
    const params::Pipeline* pipeline_;
};

/// Realtime-side view of one node invocation.
struct NodeContext {
    std::span<const audio::View<const float>> inputs{};
    std::span<const audio::View<float>> outputs{};
    Frames frames = 0;
    base::SamplePosition position = 0;
    const LaneSource* lanes = nullptr;
    rt::Realtime* rt = nullptr;

    /// The lane of a parameter of the product's table; a constant 0 lane when there is no source.
    [[nodiscard]] params::Lane lane(std::uint32_t param) const noexcept {
        return lanes != nullptr ? lanes->lane(param, frames) : params::Lane::constant(0.0f, frames);
    }
};

/// Control-side preparation data.
struct NodeSetup {
    double sampleRate = 48000.0;
    Frames maxFrames = 512;
    std::span<const std::uint32_t> inputChannels{};  ///< channel count per input port, after negotiation
    std::span<const std::uint32_t> outputChannels{}; ///< channel count per output port
    const base::NonRealtime* nrt = nullptr;
};

/// A port's declared shape. `channels == 0` means "same as the node's first input" (or, for a
/// node without inputs, an error).
struct PortSpec {
    const char* name = "";
    std::uint32_t channels = 0;
};

/// Static description of a node kind.
struct NodeInfo {
    const char* kind = "";
    std::span<const PortSpec> inputs{};
    std::span<const PortSpec> outputs{};
    bool inPlace = false; ///< output port i may share the buffer of input port i
};

/// Configuration a Patch attaches to a node: named numbers and parameter bindings (indices into
/// the product's parameter table). Control-side only.
struct NodeConfig {
    std::map<std::string, double> values;
    std::map<std::string, std::uint32_t> params;

    [[nodiscard]] double value(const char* name, double fallback) const;
    [[nodiscard]] std::uint32_t param(const char* name, std::uint32_t fallback) const;
    [[nodiscard]] bool hasParam(const char* name) const;
};

/// Signal state that survives a plan swap. Nodes derive their own block type; the layout key
/// lets the adopting node check that the previous block has the shape it expects.
class StateBlock {
public:
    virtual ~StateBlock() = default;
    [[nodiscard]] virtual std::uint64_t layoutKey() const noexcept KEEL_RT = 0;
    virtual void reset() noexcept = 0;
};

class Node {
public:
    virtual ~Node() = default;

    [[nodiscard]] virtual const NodeInfo& info() const noexcept = 0;

    /// Control: allocate everything process() needs (RS-3). Called once per plan.
    [[nodiscard]] virtual base::Status prepare(const NodeSetup& setup) = 0;

    /// Realtime: render `context.frames` frames. Outputs are fully written by the node.
    virtual void process(NodeContext& context) noexcept = 0;

    /// Realtime-safe: clear signal state, keep allocations.
    virtual void reset() noexcept {}

    /// Constant between prepare() calls.
    [[nodiscard]] virtual Frames latency() const noexcept { return 0; }

    /// Extra lines for Plan::describe() (Control side), empty by default.
    [[nodiscard]] virtual std::string describe() const { return {}; }

    /// The node's state block, or null when it has no state worth carrying across plans.
    [[nodiscard]] virtual StateBlock* state() noexcept KEEL_RT { return nullptr; }

    /// Takes `previous`'s state block if its layout matches; returns whether it did. Realtime
    /// (nonblocking: a pointer swap after a layout check, RS-16).
    virtual bool adoptState(Node& previous) noexcept KEEL_RT {
        static_cast<void>(previous);
        return false;
    }

    /// An address identifying the concrete type for adoption checks (set by types that adopt
    /// across instances of themselves); null for nodes that adopt through state blocks only.
    [[nodiscard]] const void* adoptionTag() const noexcept KEEL_RT { return adoptionTag_; }

protected:
    const void* adoptionTag_ = nullptr;
};

/// The stable identity of a node inside a patch: chosen by the product, kept across edits, and
/// the key for state adoption.
using NodeIdentity = std::uint64_t;

using NodeFactory = std::unique_ptr<Node> (*)(const NodeConfig& config);

/// Kind name to factory. Control-side; a plan holds instances, never the registry.
class NodeRegistry {
public:
    void add(const std::string& kind, NodeFactory factory);
    [[nodiscard]] NodeFactory find(const std::string& kind) const;
    [[nodiscard]] std::unique_ptr<Node> create(const std::string& kind, const NodeConfig& config) const;

private:
    std::map<std::string, NodeFactory> factories_;
};

/// Helper for state blocks owned through a unique_ptr with the standard adoption check.
template <class Block>
class StatefulNode : public Node {
public:
    [[nodiscard]] StateBlock* state() noexcept KEEL_RT override { return state_.get(); }

    bool adoptState(Node& previous) noexcept KEEL_RT override {
        StateBlock* theirs = previous.state();
        if (theirs == nullptr || state_ == nullptr || theirs->layoutKey() != state_->layoutKey()) {
            return false;
        }
        // Pointer swap (unique_ptr::swap exchanges pointers and never deletes, so the effect
        // analysis accepts it): the previous node now owns our fresh block and is about to be
        // retired. Same layout key means the same concrete block type, so the cast is sound.
        auto* other = static_cast<StatefulNode*>(&previous);
        state_.swap(other->state_);
        return true;
    }

protected:
    std::unique_ptr<Block> state_;
};

} // namespace keel::graph
