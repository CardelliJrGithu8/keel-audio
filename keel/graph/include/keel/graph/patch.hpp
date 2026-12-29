#pragma once

#include <keel/base/types.hpp>
#include <keel/graph/node.hpp>

#include <cstdint>
#include <string>
#include <vector>

// The editable description of a graph (docs/ARCHITECTURE.md §8). A Patch is plain data on the
// Control side: nodes by kind with a stable identity and a configuration, the graph's own input
// and output ports, and connections between ports. Several connections into one input are summed
// by the compiler; one output may feed any number of inputs. A connection marked as feedback
// closes a cycle and is rendered through a delay of at least the maximum block size (ADR-0008),
// aligned to the absolute sample position. Patches are validated by the Compiler, not here.

namespace keel::graph {

/// Where a connection endpoint lives.
enum class Endpoint : std::uint8_t {
    GraphInput,  ///< `port` indexes Patch::inputs
    GraphOutput, ///< `port` indexes Patch::outputs
    Node,        ///< `node` indexes Patch::nodes, `port` its input or output port
};

struct PortRef {
    Endpoint endpoint = Endpoint::Node;
    std::uint32_t node = 0;
    std::uint32_t port = 0;

    [[nodiscard]] static PortRef graphInput(std::uint32_t port) noexcept { return {Endpoint::GraphInput, 0, port}; }
    [[nodiscard]] static PortRef graphOutput(std::uint32_t port) noexcept { return {Endpoint::GraphOutput, 0, port}; }
    [[nodiscard]] static PortRef of(std::uint32_t node, std::uint32_t port) noexcept { return {Endpoint::Node, node, port}; }

    [[nodiscard]] bool operator==(const PortRef&) const noexcept = default;
};

struct Connection {
    PortRef from;            ///< a graph input or a node output
    PortRef to;              ///< a node input or a graph output
    bool feedback = false;   ///< closes a cycle through a delay
    Frames feedbackDelay = 0; ///< requested delay in frames; raised to the maximum block size
};

struct PatchNode {
    static constexpr std::uint32_t kNoParam = 0xFFFFFFFFu;

    NodeIdentity identity = 0; ///< stable across edits; 0 means "no continuity"
    std::string kind;
    std::string name;
    NodeConfig config;
    bool bypassed = false;               ///< compile-time bypass: the node becomes a copy
    std::uint32_t bypassParam = kNoParam; ///< runtime bypass: a parameter lane crossfades dry and wet (1 = bypassed)
};

struct GraphPort {
    std::string name;
    std::uint32_t channels = 2;
};

/// A set of nodes that run at `factor` times the sample rate (2 or 4). Every connection that
/// crosses the group's boundary goes through a half-band cascade (dsp::Oversampler); the group
/// reports the cascade's round-trip latency plus the inner latency, padded to whole outer frames.
/// The group's identity keys state adoption of its resamplers; the inner nodes keep their own.
/// Limits (v0): a node belongs to at most one group, feedback connections may not cross a
/// boundary, the group's outputs take the channel count of its first input, and parameter lanes
/// inside the group are block-constant (the value at the block's first frame).
struct OversampleGroup {
    NodeIdentity identity = 0;
    std::uint32_t factor = 2;
    std::vector<std::uint32_t> nodes; ///< indices into Patch::nodes
    std::uint32_t taps = 0;           ///< half-band taps; 0 = dsp::Oversampler::kDefaultTaps
};

struct Patch {
    std::vector<PatchNode> nodes;
    std::vector<GraphPort> inputs;
    std::vector<GraphPort> outputs;
    std::vector<Connection> connections;
    std::vector<OversampleGroup> groups;
    bool alignLatency = true; ///< insert compensation delays where paths of different latency meet

    std::uint32_t addNode(NodeIdentity identity, std::string kind, std::string name = {}, NodeConfig config = {});
    std::uint32_t addInput(std::string name, std::uint32_t channels);
    std::uint32_t addOutput(std::string name, std::uint32_t channels);
    void connect(PortRef from, PortRef to);
    void connectFeedback(PortRef from, PortRef to, Frames delay = 0);
    std::uint32_t addGroup(NodeIdentity identity, std::uint32_t factor, std::vector<std::uint32_t> nodes, std::uint32_t taps = 0);
    [[nodiscard]] const PatchNode* findByIdentity(NodeIdentity identity) const noexcept;
};

} // namespace keel::graph
