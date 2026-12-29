// The processor conformance suite (RS-9) instantiated for a model with an optional sidechain input,
// so that the sidechain contract (docs/adr/0049-sidechain-inputs.md) is covered where every model's
// contract is: a live sidechain under every block plan, the bus deactivated, and non-finite samples
// on it that leave no state behind.

#include <keel/processor/testing/sidechain_model.hpp>

#include "../processor/processor_conformance.hpp"

using namespace keel;
using keel::processor::testing::SidechainModel;

namespace {

conformance::Script sidechainScript() {
    conformance::Script script;
    script.name = "SidechainModel";
    script.total = 2048;
    script.maxFrames = 512;
    script.automation.push_back(conformance::Script::Point{
        0, SidechainModel::table().indexOf(SidechainModel::kAmountId).value_or(0), 0.75f});
    script.automation.push_back(conformance::Script::Point{
        700, SidechainModel::table().indexOf(SidechainModel::kAmountId).value_or(0), 0.25f});
    script.bypassToggles.push_back(1500);
    // Liveness (check 7): declared off, with the reason, because this is the case the check is
    // wrong for. Its one control is a ducking amount, so more of it means LESS output by design -
    // exactly the shape the fall tolerance forbids. What would be worth gating here is the duck
    // depth measured against the sidechain that caused it, which is a two-input relation this
    // template cannot express.
    script.liveness.reasonOff = "its only control is a ducking amount: more of it means less output by design, which "
                                "is the shape a rising sweep forbids";
    script.movingControls.gate = true; // check 9: the framework's own models gate it
    return script;
}

} // namespace

KEEL_TEST(conformance_processor_sidechain_model) {
    const base::NonRealtime nrt;
    processor::HostLink link;
    conformance::runProcessorConformance(
        ctx, nrt, [&]() { return processor::Instance::create<SidechainModel>(nrt, link); }, sidechainScript());
}
