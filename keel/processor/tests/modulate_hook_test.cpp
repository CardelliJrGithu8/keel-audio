// The modulation hook: a model with `modulate` is called once per control tick before the
// parameters are evaluated, and what it writes into the ModulationInput reaches the lanes.

#include <keel/processor/testing/gain_model.hpp>
#include <keel/processor/testing/host.hpp>
#include <keel/testing/test.hpp>

using namespace keel;
using namespace keel::processor;

namespace {

/// The gain model plus a modulate hook that adds a constant to the gain each tick.
class ModulatedGain : public processor::testing::GainModel {
public:
    void modulate(const params::Tick& tick, params::ModulationInput& input) noexcept {
        ++calls;
        lastTickPosition = tick.position;
        input.add(0, amount); // gain: normalized modulation
    }
    ProcessStatus process(Block& block) noexcept {
        lastGain = block.lane(0).last();
        return processor::testing::GainModel::process(block);
    }
    float amount = 0.25f;
    std::uint32_t calls = 0;
    std::int64_t lastTickPosition = -1;
    float lastGain = 0.0f;
};

static_assert(ModulatingModel<ModulatedGain>);
static_assert(!ModulatingModel<processor::testing::GainModel>);

struct Link final : HostLink {};

} // namespace

KEEL_TEST(instance_calls_modulate_at_every_control_tick) {
    const base::NonRealtime nrt;
    Link link;
    processor::testing::Host host(nrt, Instance::create<ModulatedGain>(nrt, link));
    KEEL_REQUIRE(host.configure(48000.0, 128).ok());
    ModulatedGain* model = host.instance().modelAs<ModulatedGain>();
    KEEL_REQUIRE(model != nullptr);
    static_cast<void>(host.process(128, 0));
    KEEL_CHECK_EQ(model->calls, 4u); // 128 frames at a 32-frame control interval
    KEEL_CHECK_EQ(model->lastTickPosition, std::int64_t{96});
    // Gain is linear 0..2 with default 1.0 (normalized 0.5): +0.25 normalized is 1.5 plain.
    KEEL_CHECK_NEAR(model->lastGain, 1.5f, 1e-5f);
    model->amount = -0.5f; // clamps at the range's low end
    static_cast<void>(host.process(64, 128));
    KEEL_CHECK_EQ(model->calls, 6u);
    KEEL_CHECK_NEAR(model->lastGain, 0.0f, 1e-5f);
}

KEEL_TEST(models_without_modulate_run_the_plain_pipeline) {
    const base::NonRealtime nrt;
    Link link;
    processor::testing::Host host(nrt, Instance::create<processor::testing::GainModel>(nrt, link));
    KEEL_REQUIRE(host.configure(48000.0, 64).ok());
    KEEL_CHECK(host.process(64, 0) == ProcessStatus::Continue);
    KEEL_CHECK_EQ(host.instance().modelAs<processor::testing::GainModel>()->blocks(), std::uint64_t{1});
}
