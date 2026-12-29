#include <keel/graph/oversample_group.hpp>

#include <keel/graph/compiler.hpp>

#include <algorithm>
#include <map>
#include <sstream>
#include <utility>

namespace keel::graph {

// ---- lowering ----------------------------------------------------------------------------------

LoweredPatch lowerGroups(const Patch& patch) {
    LoweredPatch out;
    if (patch.groups.empty()) {
        out.outer = patch;
        return out;
    }
    const std::uint32_t n = static_cast<std::uint32_t>(patch.nodes.size());
    std::vector<std::uint32_t> groupOf(n, Plan::kNone);
    for (std::uint32_t g = 0; g < patch.groups.size(); ++g) {
        const OversampleGroup& group = patch.groups[g];
        if (!(group.factor == 2 || group.factor == 4)) {
            out.diagnostics.push_back("group " + std::to_string(g) + ": factor must be 2 or 4");
        }
        if (group.identity == 0) {
            out.diagnostics.push_back("group " + std::to_string(g) + ": needs a non-zero identity");
        }
        for (const PatchNode& node : patch.nodes) {
            if (node.identity != 0 && node.identity == group.identity) {
                out.diagnostics.push_back("group " + std::to_string(g) + ": identity " + std::to_string(group.identity) +
                                          " is also used by node '" + node.name + "'");
            }
        }
        for (const std::uint32_t member : group.nodes) {
            if (member >= n) {
                out.diagnostics.push_back("group " + std::to_string(g) + ": node " + std::to_string(member) + " does not exist");
                continue;
            }
            if (groupOf[member] != Plan::kNone) {
                out.diagnostics.push_back("group " + std::to_string(g) + ": node '" + patch.nodes[member].name +
                                          "' is already in group " + std::to_string(groupOf[member]));
                continue;
            }
            groupOf[member] = g;
        }
    }
    if (!out.diagnostics.empty()) {
        return out;
    }

    // Outer node list: ungrouped nodes keep their order; one "oversample" node per group follows.
    Patch& outer = out.outer;
    outer.inputs = patch.inputs;
    outer.outputs = patch.outputs;
    outer.alignLatency = patch.alignLatency;
    std::vector<std::uint32_t> outerIndex(n, Plan::kNone); // ungrouped node -> outer index
    std::vector<std::uint32_t> innerIndex(n, Plan::kNone); // grouped node -> index inside its group's patch
    for (std::uint32_t i = 0; i < n; ++i) {
        if (groupOf[i] == Plan::kNone) {
            outerIndex[i] = static_cast<std::uint32_t>(outer.nodes.size());
            outer.nodes.push_back(patch.nodes[i]);
        }
    }
    out.groups.resize(patch.groups.size());
    std::vector<std::uint32_t> groupNodeIndex(patch.groups.size());
    for (std::uint32_t g = 0; g < patch.groups.size(); ++g) {
        const OversampleGroup& group = patch.groups[g];
        LoweredGroup& lowered = out.groups[g];
        lowered.identity = group.identity;
        lowered.factor = group.factor;
        lowered.taps = group.taps;
        lowered.name = "oversample x" + std::to_string(group.factor);
        lowered.inner.alignLatency = patch.alignLatency;
        for (const std::uint32_t member : group.nodes) {
            innerIndex[member] = static_cast<std::uint32_t>(lowered.inner.nodes.size());
            lowered.inner.nodes.push_back(patch.nodes[member]);
        }
        PatchNode node;
        node.identity = group.identity;
        node.kind = GroupNode::kKind;
        node.name = lowered.name;
        node.config.values["group"] = static_cast<double>(g);
        groupNodeIndex[g] = static_cast<std::uint32_t>(outer.nodes.size());
        outer.nodes.push_back(std::move(node));
    }

    // Connections. Boundary crossings create group ports, deduplicated per inner endpoint.
    std::vector<std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint32_t>> inPorts(patch.groups.size());  // (inner node, port) -> group input
    std::vector<std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint32_t>> outPorts(patch.groups.size()); // (inner node, port) -> group output
    const auto groupOfRef = [&](const PortRef& ref) -> std::uint32_t {
        return ref.endpoint == Endpoint::Node ? groupOf[ref.node] : Plan::kNone;
    };
    const auto outerRef = [&](const PortRef& ref) -> PortRef {
        if (ref.endpoint != Endpoint::Node) {
            return ref;
        }
        return PortRef::of(outerIndex[ref.node], ref.port);
    };
    // Boundary ports are created once per inner endpoint; the inner connection joining the port
    // to the endpoint is added with the port, so a second crossing of the same endpoint (fan-out
    // to several outer consumers, or several outer producers summed at one inner input) reuses it.
    const auto groupInput = [&](std::uint32_t g, const PortRef& to) -> std::uint32_t {
        const std::pair<std::uint32_t, std::uint32_t> key{innerIndex[to.node], to.port};
        const auto it = inPorts[g].find(key);
        if (it != inPorts[g].end()) {
            return it->second;
        }
        const std::uint32_t port = static_cast<std::uint32_t>(out.groups[g].inner.inputs.size());
        const std::string name = patch.nodes[to.node].name + "." + std::to_string(to.port);
        out.groups[g].inner.addInput(name, 0); // channels filled at prepare
        out.groups[g].inputNames.push_back(name);
        out.groups[g].inner.connections.push_back(Connection{PortRef::graphInput(port), PortRef::of(key.first, key.second), false, 0});
        inPorts[g][key] = port;
        return port;
    };
    const auto groupOutput = [&](std::uint32_t g, const PortRef& from) -> std::uint32_t {
        const std::pair<std::uint32_t, std::uint32_t> key{innerIndex[from.node], from.port};
        const auto it = outPorts[g].find(key);
        if (it != outPorts[g].end()) {
            return it->second;
        }
        const std::uint32_t port = static_cast<std::uint32_t>(out.groups[g].inner.outputs.size());
        const std::string name = patch.nodes[from.node].name + "." + std::to_string(from.port);
        out.groups[g].inner.addOutput(name, 0);
        out.groups[g].outputNames.push_back(name);
        out.groups[g].inner.connections.push_back(Connection{PortRef::of(key.first, key.second), PortRef::graphOutput(port), false, 0});
        outPorts[g][key] = port;
        return port;
    };
    for (std::uint32_t k = 0; k < patch.connections.size(); ++k) {
        const Connection& c = patch.connections[k];
        // Endpoints outside the node table are validated later by the compiler; skip them here.
        const bool fromValid = c.from.endpoint != Endpoint::Node || c.from.node < n;
        const bool toValid = c.to.endpoint != Endpoint::Node || c.to.node < n;
        if (!fromValid || !toValid) {
            outer.connections.push_back(c);
            continue;
        }
        const std::uint32_t gFrom = groupOfRef(c.from);
        const std::uint32_t gTo = groupOfRef(c.to);
        if (gFrom == Plan::kNone && gTo == Plan::kNone) {
            Connection outerConnection = c;
            outerConnection.from = outerRef(c.from);
            outerConnection.to = outerRef(c.to);
            outer.connections.push_back(outerConnection);
            continue;
        }
        if (gFrom == gTo) { // internal to one group
            Connection inner = c;
            inner.from = PortRef::of(innerIndex[c.from.node], c.from.port);
            inner.to = PortRef::of(innerIndex[c.to.node], c.to.port);
            out.groups[gFrom].inner.connections.push_back(inner);
            continue;
        }
        if (c.feedback) {
            out.diagnostics.push_back("connection " + std::to_string(k) + ": feedback connections may not cross an oversample group");
            continue;
        }
        // Crossing: split into an outer connection and an inner boundary port.
        PortRef from = c.from;
        PortRef to = c.to;
        if (gFrom != Plan::kNone) {
            from = PortRef::of(groupNodeIndex[gFrom], groupOutput(gFrom, c.from));
        } else {
            from = outerRef(c.from);
        }
        if (gTo != Plan::kNone) {
            to = PortRef::of(groupNodeIndex[gTo], groupInput(gTo, c.to));
        } else {
            to = outerRef(c.to);
        }
        outer.connections.push_back(Connection{from, to, false, 0});
    }
    return out;
}

// ---- GroupNode ---------------------------------------------------------------------------------

GroupNode::GroupNode(const LoweredGroup& group, const NodeRegistry& registry)
    : group_(group), registry_(&registry), factor_(group.factor) {
    adoptionTag_ = &kKind;
    inputSpecs_.reserve(group.inputNames.size());
    for (const std::string& name : group_.inputNames) {
        inputSpecs_.push_back(PortSpec{name.c_str(), 0});
    }
    outputSpecs_.reserve(group.outputNames.size());
    for (const std::string& name : group_.outputNames) {
        outputSpecs_.push_back(PortSpec{name.c_str(), 0}); // follows the first input
    }
    info_ = NodeInfo{kKind, std::span<const PortSpec>(inputSpecs_), std::span<const PortSpec>(outputSpecs_), false};
}

base::Status GroupNode::prepare(const NodeSetup& setup) {
    diagnostics_.clear();
    if (setup.nrt == nullptr) {
        return base::makeError(base::Domain::Graph, 2, "oversample group: NonRealtime token required");
    }
    maxFrames_ = setup.maxFrames;
    const Frames innerFrames = setup.maxFrames * factor_;
    // Fill the boundary ports' channel counts from the negotiated outer counts.
    for (std::size_t p = 0; p < group_.inner.inputs.size(); ++p) {
        group_.inner.inputs[p].channels = p < setup.inputChannels.size() ? setup.inputChannels[p] : 0;
    }
    for (std::size_t p = 0; p < group_.inner.outputs.size(); ++p) {
        group_.inner.outputs[p].channels = p < setup.outputChannels.size() ? setup.outputChannels[p] : 0;
    }
    Setup innerSetup;
    innerSetup.sampleRate = setup.sampleRate * factor_;
    innerSetup.maxFrames = innerFrames;
    innerSetup.nrt = setup.nrt;
    CompileResult result = compile(group_.inner, *registry_, innerSetup);
    diagnostics_ = std::move(result.diagnostics);
    if (!result.ok()) {
        return base::makeError(base::Domain::Graph, 3, "oversample group: the inner patch did not compile (see GroupNode::diagnostics)");
    }
    inner_ = std::move(result.plan);
    const std::uint32_t taps = group_.taps == 0 ? dsp::Oversampler::kDefaultTaps : group_.taps;
    const std::uint32_t innerLatency = inner_->latency();
    inputs_.clear();
    inputs_.resize(group_.inner.inputs.size());
    for (std::size_t p = 0; p < inputs_.size(); ++p) {
        Port& port = inputs_[p];
        port.channels = group_.inner.inputs[p].channels;
        port.resampler.prepare(*setup.nrt, port.channels, factor_, setup.maxFrames, taps, dsp::Oversampler::kDefaultBeta, innerLatency);
        port.storage.assign(static_cast<std::size_t>(port.channels) * innerFrames, 0.0f);
        port.pointers.resize(port.channels);
        for (std::uint32_t c = 0; c < port.channels; ++c) {
            port.pointers[c] = port.storage.data() + static_cast<std::size_t>(c) * innerFrames;
        }
    }
    outputs_.clear();
    outputs_.resize(group_.inner.outputs.size());
    for (std::size_t p = 0; p < outputs_.size(); ++p) {
        Port& port = outputs_[p];
        port.channels = group_.inner.outputs[p].channels;
        port.resampler.prepare(*setup.nrt, port.channels, factor_, setup.maxFrames, taps, dsp::Oversampler::kDefaultBeta, innerLatency);
        port.storage.assign(static_cast<std::size_t>(port.channels) * innerFrames, 0.0f);
        port.pointers.resize(port.channels);
        for (std::uint32_t c = 0; c < port.channels; ++c) {
            port.pointers[c] = port.storage.data() + static_cast<std::size_t>(c) * innerFrames;
        }
    }
    innerInputViews_.assign(inputs_.size(), audio::View<const float>{});
    innerOutputViews_.assign(outputs_.size(), audio::View<float>{});
    // Latency: every port's resampler pads the same total, so any of them gives the group's figure.
    latency_ = !outputs_.empty() ? outputs_[0].resampler.latency()
                                 : (!inputs_.empty() ? inputs_[0].resampler.latency() : (innerLatency + factor_ - 1) / factor_);
    return base::Status::success();
}

void GroupNode::process(NodeContext& context) noexcept {
    const Frames frames = context.frames;
    const Frames innerFrames = frames * factor_;
    for (std::size_t p = 0; p < inputs_.size() && p < context.inputs.size(); ++p) {
        Port& port = inputs_[p];
        const audio::View<const float> in = context.inputs[p];
        for (std::uint32_t c = 0; c < port.channels && c < in.numChannels(); ++c) {
            port.resampler.up(c, in.data(c), frames, port.pointers[c]);
        }
        innerInputViews_[p] = audio::View<const float>(port.pointers.data(), port.channels, innerFrames);
    }
    for (std::size_t p = 0; p < outputs_.size(); ++p) {
        Port& port = outputs_[p];
        innerOutputViews_[p] = audio::View<float>(port.pointers.data(), port.channels, innerFrames);
    }
    const BlockConstantLanes lanes(context.lanes, frames);
    ExecContext inner;
    inner.inputs = innerInputViews_;
    inner.outputs = innerOutputViews_;
    inner.frames = innerFrames;
    inner.position = context.position * static_cast<base::SamplePosition>(factor_);
    inner.lanes = &lanes;
    inner.rt = context.rt;
    inner_->execute(inner);
    for (std::size_t p = 0; p < outputs_.size() && p < context.outputs.size(); ++p) {
        Port& port = outputs_[p];
        const audio::View<float> out = context.outputs[p];
        for (std::uint32_t c = 0; c < port.channels && c < out.numChannels(); ++c) {
            port.resampler.down(c, port.pointers[c], frames, out.data(c));
        }
    }
}

void GroupNode::reset() noexcept {
    if (inner_ != nullptr) {
        inner_->reset();
    }
    for (Port& port : inputs_) {
        port.resampler.reset();
    }
    for (Port& port : outputs_) {
        port.resampler.reset();
    }
}

bool GroupNode::adoptState(Node& previous) noexcept {
    if (previous.adoptionTag() != &kKind) {
        return false;
    }
    auto& other = static_cast<GroupNode&>(previous);
    if (other.factor_ != factor_ || other.inputs_.size() != inputs_.size() || other.outputs_.size() != outputs_.size() ||
        inner_ == nullptr || other.inner_ == nullptr) {
        return false;
    }
    for (std::size_t p = 0; p < inputs_.size(); ++p) {
        if (inputs_[p].resampler.layoutKey() != other.inputs_[p].resampler.layoutKey()) {
            return false;
        }
    }
    for (std::size_t p = 0; p < outputs_.size(); ++p) {
        if (outputs_[p].resampler.layoutKey() != other.outputs_[p].resampler.layoutKey()) {
            return false;
        }
    }
    for (std::size_t p = 0; p < inputs_.size(); ++p) {
        inputs_[p].resampler.swapState(other.inputs_[p].resampler);
    }
    for (std::size_t p = 0; p < outputs_.size(); ++p) {
        outputs_[p].resampler.swapState(other.outputs_[p].resampler);
    }
    static_cast<void>(inner_->adoptStateFrom(*other.inner_));
    return true;
}

std::string GroupNode::describe() const {
    std::ostringstream s;
    s << "oversample x" << factor_ << ": " << inputs_.size() << " in, " << outputs_.size() << " out, latency " << latency_
      << " frames" << (inner_ != nullptr ? " at the inner rate:\n" : " (not prepared)\n");
    if (inner_ != nullptr) {
        s << inner_->describe();
    }
    return s.str();
}

} // namespace keel::graph
