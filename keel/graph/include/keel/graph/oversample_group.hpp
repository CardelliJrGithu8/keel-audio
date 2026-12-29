#pragma once

#include <keel/dsp/halfband.hpp>
#include <keel/graph/node.hpp>
#include <keel/graph/patch.hpp>
#include <keel/graph/plan.hpp>

#include <memory>
#include <string>
#include <vector>

// Oversample groups (ADR-0008 step 7). The compiler lowers a Patch with groups into an outer
// patch whose group members are replaced by one GroupNode each; the group's members and their
// internal connections become an inner Patch compiled at `factor` times the rate with `factor`
// times the block size. Boundary crossings become the group node's ports: every input port is
// upsampled into an inner buffer, the inner plan executes, and every output port is decimated.
// Latency is the resampler cascade's round trip plus the inner plan's, padded to whole outer
// frames (dsp::Oversampler). State adoption swaps the resampler histories and delegates to the
// inner plan, so an edit outside a group leaves the group's signal untouched.

namespace keel::graph {

/// Lanes inside a group: block-constant at the outer block's first value (v0 limit).
class BlockConstantLanes final : public LaneSource {
public:
    BlockConstantLanes(const LaneSource* outer, Frames outerFrames) noexcept : outer_(outer), outerFrames_(outerFrames) {}
    [[nodiscard]] params::Lane lane(std::uint32_t param, Frames frames) const noexcept override {
        const float value = outer_ != nullptr ? outer_->lane(param, outerFrames_).at(0) : 0.0f;
        return params::Lane::constant(value, frames);
    }

private:
    const LaneSource* outer_;
    Frames outerFrames_;
};

/// What lowering produces for one group.
struct LoweredGroup {
    NodeIdentity identity = 0;
    std::uint32_t factor = 2;
    std::uint32_t taps = 0;
    std::string name;
    Patch inner;                       ///< members, internal connections, boundary ports (channels filled at prepare)
    std::vector<std::string> inputNames;
    std::vector<std::string> outputNames;
};

/// A Patch with its groups replaced by "oversample" nodes; `groups[k]` describes the k-th such node
/// (the node's config value "group" holds k).
struct LoweredPatch {
    Patch outer;
    std::vector<LoweredGroup> groups;
    std::vector<std::string> diagnostics;
    [[nodiscard]] bool ok() const noexcept { return diagnostics.empty(); }
};

[[nodiscard]] LoweredPatch lowerGroups(const Patch& patch);

class GroupNode final : public Node {
public:
    static constexpr char kKind[] = "oversample"; ///< the kind name and the adoption tag address

    GroupNode(const LoweredGroup& group, const NodeRegistry& registry);

    [[nodiscard]] const NodeInfo& info() const noexcept override { return info_; }
    [[nodiscard]] base::Status prepare(const NodeSetup& setup) override;
    void process(NodeContext& context) noexcept override;
    void reset() noexcept override;
    [[nodiscard]] Frames latency() const noexcept override { return latency_; }
    [[nodiscard]] std::string describe() const override;
    [[nodiscard]] StateBlock* state() noexcept KEEL_RT override { return nullptr; }
    bool adoptState(Node& previous) noexcept KEEL_RT override;

    [[nodiscard]] std::uint32_t factor() const noexcept { return factor_; }
    [[nodiscard]] const Plan* inner() const noexcept { return inner_.get(); }
    [[nodiscard]] const std::vector<std::string>& diagnostics() const noexcept { return diagnostics_; }

private:
    struct Port {
        dsp::Oversampler resampler;
        std::vector<float> storage; ///< channels x maxFrames x factor, inner rate
        std::vector<float*> pointers;
        std::uint32_t channels = 0;
    };

    LoweredGroup group_;
    const NodeRegistry* registry_;
    std::uint32_t factor_;
    std::vector<PortSpec> inputSpecs_;
    std::vector<PortSpec> outputSpecs_;
    NodeInfo info_{};
    std::unique_ptr<Plan> inner_;
    std::vector<Port> inputs_;
    std::vector<Port> outputs_;
    std::vector<audio::View<const float>> innerInputViews_;
    std::vector<audio::View<float>> innerOutputViews_;
    Frames maxFrames_ = 0;
    Frames latency_ = 0;
    std::vector<std::string> diagnostics_;
};

} // namespace keel::graph
