// A model's own Control work (Model::serviceControl): Virtual Theremin's ask, its KEEL_AUDIT.md §5.5 on
// 2026-10-03, so that a camera can play the instrument with no editor open. What the Instance promises:
// the model is serviced in every lifecycle state, with the instance's own bridge, and its edits wait for
// the adapter like an editor's. Each adapter's tests drive their format's tick.

#include <keel/base/mutex.hpp>
#include <keel/processor/instance.hpp>
#include <keel/processor/testing/control_tick_model.hpp>
#include <keel/processor/testing/gain_model.hpp>
#include <keel/processor/testing/host.hpp>
#include <keel/testing/test.hpp>

#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

using namespace keel;
using namespace keel::processor;
using keel::base::NonRealtime;
using keel::processor::testing::ControlTickModel;
using keel::processor::testing::GainModel;
using keel::processor::testing::Host;

namespace {

constexpr double kRate = 48000.0;
constexpr Frames kMax = 256;

void tick(Instance& instance) {
    base::LockGuard lock(instance.controlMutex());
    instance.serviceControl();
}

/// What drainEdits hands an adapter, in order.
std::vector<params::EditEvent> drain(Instance& instance) {
    std::vector<params::EditEvent> edits;
    static_cast<void>(instance.bridge().drainEdits([&](const params::EditEvent& edit) noexcept { edits.push_back(edit); }));
    return edits;
}

} // namespace

KEEL_TEST(processor_a_model_with_control_work_is_serviced_in_every_lifecycle_state_with_the_instances_bridge) {
    const NonRealtime nrt;
    Host host(nrt, Instance::create<ControlTickModel>(nrt, nullHostLink()));
    Instance& instance = host.instance();
    ControlTickModel* model = instance.modelAs<ControlTickModel>();
    KEEL_REQUIRE(model != nullptr);
    KEEL_CHECK(instance.servicesControl());
    const std::uint32_t gain = instance.parameters().indexOf(GainModel::kGainId).value_or(0);

    // Created, never configured: serviced all the same, since a host loads a plug-in long before it plays.
    KEEL_CHECK(instance.lifecycle() == Instance::Lifecycle::Created);
    model->moveTo(0.25f);
    tick(instance);
    KEEL_CHECK_EQ(model->ticks(), 1u);
    KEEL_CHECK(model->bridge() == &instance.bridge());
    KEEL_CHECK_NEAR(instance.values().get(gain), 0.25f, 1e-6f);
    KEEL_CHECK(instance.bridge().gestureActive(gain));
    KEEL_CHECK(instance.bridge().dirty()); // an edit like any other: the host is told the state changed
    std::vector<params::EditEvent> edits = drain(instance);
    KEEL_REQUIRE_EQ(edits.size(), 2u); // what an adapter sends the host: the gesture, then the value
    KEEL_CHECK(edits[0].kind == params::EditEvent::Kind::GestureBegin);
    KEEL_CHECK(edits[1].kind == params::EditEvent::Kind::Value);
    KEEL_CHECK_EQ(edits[1].param, gain);
    KEEL_CHECK_NEAR(edits[1].plain, 0.25f, 1e-6f);

    // Active: the value the tick set is the value the audio hears in the next block.
    KEEL_REQUIRE(host.configure(kRate, kMax).ok());
    model->moveTo(0.5f);
    tick(instance);
    KEEL_CHECK_EQ(model->ticks(), 2u);
    for (std::uint32_t c = 0; c < host.input().numChannels(); ++c) {
        for (Frames f = 0; f < 64; ++f) {
            host.input().data(c)[f] = 1.0f;
        }
    }
    KEEL_CHECK(host.process(64, 0) == ProcessStatus::Continue);
    const float heard = host.output().data(0)[63];
    KEEL_CHECK_NEAR(heard, 0.5f, 1e-6f);

    // Configured but inactive (a host between activations), and the gesture ended there.
    instance.deactivate();
    KEEL_CHECK(instance.lifecycle() == Instance::Lifecycle::Configured);
    model->letGo();
    tick(instance);
    KEEL_CHECK_EQ(model->ticks(), 3u);
    KEEL_CHECK_FALSE(instance.bridge().gestureActive(gain));
    edits = drain(instance);
    KEEL_REQUIRE(!edits.empty());
    KEEL_CHECK(edits.back().kind == params::EditEvent::Kind::GestureEnd);
    std::printf("    3 ticks: created, active (the block heard %.3f), inactive; the gesture began and ended\n",
                static_cast<double>(heard));
}

namespace {

/// A model whose destructor lets go of the gesture it holds, through the bridge it kept from its Control
/// work: what Virtual Theremin's camera driver does when the plug-in is unloaded mid-performance.
class LettingGoModel : public GainModel {
public:
    explicit LettingGoModel(int* released) noexcept : released_(released) {}
    LettingGoModel(const LettingGoModel&) = delete;
    LettingGoModel& operator=(const LettingGoModel&) = delete;
    ~LettingGoModel() {
        const std::uint32_t gain = table().indexOf(kGainId).value_or(0);
        if (bridge_ != nullptr && bridge_->gestureActive(gain)) {
            bridge_->endGesture(gain);
            ++*released_;
        }
    }

    void serviceControl(ControlBridge& bridge) {
        bridge_ = &bridge;
        const std::uint32_t gain = table().indexOf(kGainId).value_or(0);
        if (!bridge.gestureActive(gain)) {
            bridge.beginGesture(gain);
        }
        bridge.set(gain, 0.75f);
    }

private:
    ControlBridge* bridge_ = nullptr;
    int* released_;
};

} // namespace

// An Instance destroys its model before anything else it owns, so the bridge a model kept from its Control
// work is alive in the model's destructor. Until 2026-10-03 members died in the reverse of their
// declaration, which took the model last, after the store the bridge fronts (found by Virtual Theremin).
// A plain build reads the freed store without a sign; the AddressSanitizer leg is the one that fails on it.
KEEL_TEST(processor_a_model_is_destroyed_while_the_bridge_it_kept_is_alive) {
    int released = 0;
    {
        const NonRealtime nrt;
        std::unique_ptr<Instance> instance = Instance::create<LettingGoModel>(nrt, nullHostLink(), &released);
        KEEL_REQUIRE(instance != nullptr);
        tick(*instance); // a gesture begins
        KEEL_REQUIRE(instance->bridge().gestureActive(instance->parameters().indexOf(GainModel::kGainId).value_or(0)));
    }
    KEEL_CHECK_EQ(released, 1); // the destructor found the gesture and ended it
}

KEEL_TEST(processor_a_model_without_control_work_is_not_serviced_and_nothing_moves) {
    const NonRealtime nrt;
    Host host(nrt, Instance::create<GainModel>(nrt, nullHostLink()));
    Instance& instance = host.instance();
    KEEL_CHECK_FALSE(instance.servicesControl());
    KEEL_REQUIRE(host.configure(kRate, kMax).ok());
    const std::uint32_t gain = instance.parameters().indexOf(GainModel::kGainId).value_or(0);
    const float before = instance.values().get(gain);
    tick(instance);
    KEEL_CHECK_EQ(instance.values().get(gain), before);
    KEEL_CHECK_EQ(instance.bridge().pendingEdits(), 0u);
    KEEL_CHECK_FALSE(instance.bridge().dirty());
}
