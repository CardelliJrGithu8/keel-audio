// Three things a model could not do, asked for by the Chaos Engine session on 2026-11-13
// (docs/reviews/2026-11-12-review-follow-up.md, 5.2):
// - a host's save is taken after the model's own Control work, not before it (Instance::saveBytes);
// - a model reads the values a load brings while it loads (ValueBindingModel);
// - a flush tells the model every point it carried, a point at the value already held included
//   (PointFlushingModel).

#include <keel/base/mutex.hpp>
#include <keel/processor/instance.hpp>
#include <keel/processor/testing/control_tick_model.hpp>
#include <keel/processor/testing/gain_model.hpp>
#include <keel/processor/testing/host.hpp>
#include <keel/testing/test.hpp>

#include <cstdio>
#include <memory>
#include <span>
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

std::uint32_t gainIndex() { return GainModel::table().indexOf(GainModel::kGainId).value_or(0); }

/// Reads its gain from the store while it loads, through the store it was bound to.
class LoadReadingModel : public GainModel {
public:
    using GainModel::GainModel;
    void bindValues(const params::ValueStore& values) {
        values_ = &values;
        ++binds_;
    }
    [[nodiscard]] base::Status load(const state::Tree& tree, StateContext context) {
        heardDuringLoad_ = values_ != nullptr ? values_->get(gainIndex()) : -1.0f;
        return GainModel::load(tree, context);
    }
    const params::ValueStore* values_ = nullptr;
    int binds_ = 0;
    float heardDuringLoad_ = -1.0f;
};
static_assert(ValueBindingModel<LoadReadingModel>);
static_assert(!ValueBindingModel<GainModel>);

/// Keeps every point its flushes carried.
class PointKeepingModel : public GainModel {
public:
    using GainModel::GainModel;
    void flush(const events::Stream& in, events::Stream& out, std::span<const params::AutomationPoint> points) noexcept {
        static_cast<void>(in);
        static_cast<void>(out);
        ++flushes_;
        heard_.assign(points.begin(), points.end()); // a test model: it may allocate
    }
    int flushes_ = 0;
    std::vector<params::AutomationPoint> heard_;
};
static_assert(PointFlushingModel<PointKeepingModel>);
static_assert(Model<PointKeepingModel>); // its flush hides ModelBase's two-argument one, and that is enough
static_assert(!PointFlushingModel<GainModel>);

} // namespace

KEEL_TEST(processor_a_hosts_save_holds_what_the_models_control_work_stores_at_that_moment) {
    const NonRealtime nrt;
    Host host(nrt, Instance::create<ControlTickModel>(nrt, nullHostLink()));
    Instance& instance = host.instance();
    KEEL_REQUIRE(host.configure(kRate, kMax).ok());
    ControlTickModel* model = instance.modelAs<ControlTickModel>();
    KEEL_REQUIRE(model != nullptr);
    {
        base::LockGuard lock(instance.controlMutex());
        instance.serviceControl();
    }
    const std::uint32_t ticks = model->ticks();
    // The model has decided on 0.75 (a Learn's pin, a camera's hand) and its next tick has not come yet.
    model->moveTo(0.75f);
    std::vector<std::byte> bytes;
    {
        base::LockGuard lock(instance.controlMutex());
        bytes = instance.saveBytes(StateContext::Project);
    }
    KEEL_CHECK_EQ(model->ticks(), ticks + 1u);
    Host reopened(nrt, Instance::create<GainModel>(nrt, nullHostLink()));
    KEEL_REQUIRE(reopened.configure(kRate, kMax).ok());
    KEEL_REQUIRE(reopened.instance().loadBytes(bytes, StateContext::Project).ok());
    std::printf("  saved while the model held 0.75 for its next tick: the project reopens at %.2f\n",
                static_cast<double>(reopened.instance().values().get(gainIndex())));
    KEEL_CHECK_NEAR(reopened.instance().values().get(gainIndex()), 0.75f, 1e-6f);

    // A model with no Control work of its own is saved as it was: nothing is serviced.
    Host plain(nrt, Instance::create<GainModel>(nrt, nullHostLink()));
    KEEL_REQUIRE(plain.configure(kRate, kMax).ok());
    plain.instance().values().set(gainIndex(), 0.4f);
    Host again(nrt, Instance::create<GainModel>(nrt, nullHostLink()));
    KEEL_REQUIRE(again.instance().loadBytes(plain.instance().saveBytes(StateContext::Project), StateContext::Project).ok());
    KEEL_CHECK_NEAR(again.instance().values().get(gainIndex()), 0.4f, 1e-6f);
}

KEEL_TEST(processor_a_model_reads_the_values_a_load_brings_while_it_loads) {
    const NonRealtime nrt;
    Host source(nrt, Instance::create<GainModel>(nrt, nullHostLink()));
    source.instance().values().set(gainIndex(), 0.7f);
    state::Tree tree;
    source.instance().save(tree, StateContext::Preset);

    Host host(nrt, Instance::create<LoadReadingModel>(nrt, nullHostLink()));
    Instance& instance = host.instance();
    LoadReadingModel* model = instance.modelAs<LoadReadingModel>();
    KEEL_REQUIRE(model != nullptr);
    KEEL_CHECK_EQ(model->binds_, 1);                                  // once, when it was made
    KEEL_CHECK(model->values_ == &static_cast<const Instance&>(instance).values());
    KEEL_REQUIRE(host.configure(kRate, kMax).ok());
    instance.values().set(gainIndex(), 0.2f);
    KEEL_REQUIRE(instance.load(tree, StateContext::Preset).ok());
    std::printf("  the store held 0.20 and the preset brings 0.70: the model read %.2f while it loaded\n",
                static_cast<double>(model->heardDuringLoad_));
    KEEL_CHECK_NEAR(model->heardDuringLoad_, 0.7f, 1e-6f);
    KEEL_CHECK_NEAR(instance.values().get(gainIndex()), 0.7f, 1e-6f);
    KEEL_CHECK_EQ(model->binds_, 1);                                  // a load binds nothing again
}

KEEL_TEST(processor_a_flush_tells_the_model_every_point_it_carried) {
    const NonRealtime nrt;
    Host host(nrt, Instance::create<PointKeepingModel>(nrt, nullHostLink()));
    Instance& instance = host.instance();
    PointKeepingModel* model = instance.modelAs<PointKeepingModel>();
    KEEL_REQUIRE(model != nullptr);
    KEEL_REQUIRE(host.configure(kRate, kMax).ok());
    const std::uint32_t gain = gainIndex();
    instance.values().set(gain, 0.5f);
    KEEL_CHECK(host.process(64, 0) == ProcessStatus::Continue);

    // One point at the value the pipeline already holds - it moves nothing - and one that moves it.
    host.pushAutomation(0, gain, 0.5f);
    host.pushAutomation(0, gain, 0.6f);
    instance.flush(host.eventsIn(), host.eventsOut());
    KEEL_CHECK_EQ(model->flushes_, 1);
    KEEL_REQUIRE_EQ(model->heard_.size(), 2u);
    KEEL_CHECK_EQ(model->heard_[0].param, gain);
    KEEL_CHECK_EQ(model->heard_[0].value, 0.5f);
    KEEL_CHECK_EQ(model->heard_[1].value, 0.6f);
    KEEL_CHECK_NEAR(instance.values().get(gain), 0.6f, 1e-6f);  // and the pipeline applied them as before
    KEEL_CHECK_EQ(instance.automation().size(), 0u);
    std::printf("  a flush of two points, the first at the value already held: the model heard %zu\n", model->heard_.size());

    // A flush with nothing in it hands the model an empty span, not the last flush's points.
    instance.flush(host.eventsIn(), host.eventsOut());
    KEEL_CHECK_EQ(model->flushes_, 2);
    KEEL_CHECK(model->heard_.empty());
}
