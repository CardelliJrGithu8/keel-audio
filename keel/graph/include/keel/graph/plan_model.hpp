#pragma once

#include <keel/audio/view.hpp>
#include <keel/graph/node.hpp>
#include <keel/graph/patch.hpp>
#include <keel/graph/runtime.hpp>
#include <keel/processor/block.hpp>
#include <keel/processor/configure.hpp>
#include <keel/processor/model.hpp>
#include <keel/processor/spec.hpp>

#include <vector>

// A processor::Model that runs a graph (ADR-0008: the only way products and `render` execute
// plans). The Provider supplies the static contract and the patch:
//
//   static const processor::Spec& spec();                    // buses, parameters, identity
//   static Patch patch(const processor::Configure& configure); // graph ports match the buses
//   static void registerNodes(NodeRegistry& registry);         // the node kinds the patch uses
//
// Graph input port i is the Spec's input bus i and graph output port i its output bus i, with
// the negotiated channel counts; a mismatch is a configure() error with compile diagnostics.
// Products edit at runtime through runtime().setPatch(); the Instance's parameter pipeline is
// passed to every node, so nodes bound to parameters read the product's lanes.

namespace keel::graph {

template <class Provider>
class PlanModel : public processor::ModelBase {
public:
    explicit PlanModel(const base::NonRealtime& nrt) : runtime_(nrt) { Provider::registerNodes(registry_); }

    [[nodiscard]] static const processor::Spec& spec() { return Provider::spec(); }

    [[nodiscard]] base::Status configure(const processor::Configure& configure) {
        Setup setup;
        setup.sampleRate = configure.sampleRate;
        setup.maxFrames = configure.maxFrames;
        setup.nrt = configure.nrt;
        KEEL_TRY(runtime_.configure(setup));
        inputViews_.assign(spec().busCount(processor::BusDirection::Input), audio::View<const float>{});
        outputViews_.assign(spec().busCount(processor::BusDirection::Output), audio::View<float>{});
        return runtime_.setPatch(Provider::patch(configure), registry_);
    }

    void reset() noexcept { runtime_.reset(); }

    void deactivate() noexcept {
        static_cast<void>(runtime_.reclaim());
    }

    [[nodiscard]] processor::ProcessStatus process(processor::Block& block) noexcept {
        for (std::size_t i = 0; i < inputViews_.size() && i < block.inputs.size(); ++i) {
            inputViews_[i] = block.inputs[i].audio;
        }
        for (std::size_t i = 0; i < outputViews_.size() && i < block.outputs.size(); ++i) {
            outputViews_[i] = block.outputs[i].audio;
            block.outputs[i].constantMask = 0;
        }
        ExecContext context;
        context.inputs = inputViews_;
        context.outputs = outputViews_;
        context.frames = block.frames;
        context.position = block.position;
        context.params = block.params;
        context.rt = block.rt;
        context.workers = block.workers;
        context.budgetNanos = block.budgetNanos;
        static_cast<void>(runtime_.process(context));
        return processor::ProcessStatus::Continue;
    }

    [[nodiscard]] Frames latency() const noexcept { return runtime_.latency(); }

    [[nodiscard]] Runtime& runtime() noexcept { return runtime_; }
    [[nodiscard]] const Runtime& runtime() const noexcept { return runtime_; }
    [[nodiscard]] NodeRegistry& registry() noexcept { return registry_; }

private:
    NodeRegistry registry_;
    Runtime runtime_;
    std::vector<audio::View<const float>> inputViews_;
    std::vector<audio::View<float>> outputViews_;
};

} // namespace keel::graph
