#include <keel/graph/patch.hpp>

#include <utility>

namespace keel::graph {

std::uint32_t Patch::addNode(NodeIdentity identity, std::string kind, std::string name, NodeConfig config) {
    PatchNode node;
    node.identity = identity;
    node.kind = std::move(kind);
    node.name = name.empty() ? node.kind : std::move(name);
    node.config = std::move(config);
    nodes.push_back(std::move(node));
    return static_cast<std::uint32_t>(nodes.size() - 1);
}

std::uint32_t Patch::addInput(std::string name, std::uint32_t channels) {
    inputs.push_back(GraphPort{std::move(name), channels});
    return static_cast<std::uint32_t>(inputs.size() - 1);
}

std::uint32_t Patch::addOutput(std::string name, std::uint32_t channels) {
    outputs.push_back(GraphPort{std::move(name), channels});
    return static_cast<std::uint32_t>(outputs.size() - 1);
}

void Patch::connect(PortRef from, PortRef to) { connections.push_back(Connection{from, to, false, 0}); }

void Patch::connectFeedback(PortRef from, PortRef to, Frames delay) {
    connections.push_back(Connection{from, to, true, delay});
}

std::uint32_t Patch::addGroup(NodeIdentity identity, std::uint32_t factor, std::vector<std::uint32_t> groupNodes, std::uint32_t taps) {
    groups.push_back(OversampleGroup{identity, factor, std::move(groupNodes), taps});
    return static_cast<std::uint32_t>(groups.size() - 1);
}

const PatchNode* Patch::findByIdentity(NodeIdentity identity) const noexcept {
    for (const PatchNode& node : nodes) {
        if (node.identity == identity) {
            return &node;
        }
    }
    return nullptr;
}

} // namespace keel::graph
