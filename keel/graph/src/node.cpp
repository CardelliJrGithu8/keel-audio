#include <keel/graph/node.hpp>

namespace keel::graph {

double NodeConfig::value(const char* name, double fallback) const {
    const auto it = values.find(name);
    return it == values.end() ? fallback : it->second;
}

std::uint32_t NodeConfig::param(const char* name, std::uint32_t fallback) const {
    const auto it = params.find(name);
    return it == params.end() ? fallback : it->second;
}

bool NodeConfig::hasParam(const char* name) const { return params.find(name) != params.end(); }

void NodeRegistry::add(const std::string& kind, NodeFactory factory) { factories_[kind] = factory; }

NodeFactory NodeRegistry::find(const std::string& kind) const {
    const auto it = factories_.find(kind);
    return it == factories_.end() ? nullptr : it->second;
}

std::unique_ptr<Node> NodeRegistry::create(const std::string& kind, const NodeConfig& config) const {
    const NodeFactory factory = find(kind);
    return factory == nullptr ? nullptr : factory(config);
}

} // namespace keel::graph
