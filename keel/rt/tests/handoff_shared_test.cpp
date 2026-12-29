#include <keel/rt/atomic_value.hpp>
#include <keel/rt/handoff.hpp>
#include <keel/rt/shared.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <memory>

using namespace keel::base;
using namespace keel::rt;

namespace {

struct Plan {
    static inline int alive = 0;
    int id;
    explicit Plan(int i) noexcept : id(i) { ++alive; }
    ~Plan() noexcept { --alive; }
};

struct Table {
    static inline int alive = 0;
    float gain;
    explicit Table(float g) noexcept : gain(g) { ++alive; }
    ~Table() noexcept { --alive; }
};

} // namespace

KEEL_TEST(generation_set_tracks_minimum_finished) {
    GenerationSet generations;
    KEEL_CHECK_EQ(generations.minFinished(), GenerationSet::kUnbounded);
    const int32_t audio = generations.attach();
    const int32_t worker = generations.attach();
    KEEL_REQUIRE(audio >= 0);
    KEEL_REQUIRE(worker >= 0);
    KEEL_CHECK_EQ(generations.attachedCount(), 2u);
    KEEL_CHECK_EQ(generations.minFinished(), 0u);
    KEEL_CHECK_EQ(generations.advance(), 1u);
    KEEL_CHECK_EQ(generations.advance(), 2u);
    generations.finish(audio, 2);
    KEEL_CHECK_EQ(generations.minFinished(), 0u); // the worker has not finished anything
    generations.finish(worker, 1);
    KEEL_CHECK_EQ(generations.minFinished(), 1u);
    generations.detach(worker);
    KEEL_CHECK_EQ(generations.minFinished(), 2u);
    generations.detach(audio);
    KEEL_CHECK_EQ(generations.minFinished(), GenerationSet::kUnbounded);
}

KEEL_TEST(handoff_publish_adopt_retire_reclaim) {
    const NonRealtime nrt;
    Plan::alive = 0;
    GenerationSet generations;
    const int32_t audio = generations.attach();
    KEEL_REQUIRE(audio >= 0);
    {
        Handoff<Plan> handoff(nrt, generations, 8);

        uint64_t generation = generations.advance();
        KEEL_CHECK(handoff.adopt(generation) == nullptr);

        KEEL_CHECK(handoff.publish(std::make_unique<Plan>(1)) == nullptr);
        std::unique_ptr<Plan> superseded = handoff.publish(std::make_unique<Plan>(2));
        KEEL_REQUIRE(superseded != nullptr); // plan 1 was never adopted and comes back
        KEEL_CHECK_EQ(superseded->id, 1);
        superseded.reset();

        generation = generations.advance();
        Plan* active = handoff.adopt(generation);
        KEEL_REQUIRE(active != nullptr);
        KEEL_CHECK_EQ(active->id, 2);
        KEEL_CHECK_EQ(handoff.adopt(generation), active); // nothing pending: unchanged
        generations.finish(audio, generation);

        KEEL_CHECK(handoff.publish(std::make_unique<Plan>(3)) == nullptr);
        generation = generations.advance(); // plan 2 was last used in generation - 1
        active = handoff.adopt(generation);
        KEEL_REQUIRE(active != nullptr);
        KEEL_CHECK_EQ(active->id, 3);
        KEEL_CHECK_EQ(handoff.retiredCount(), 1u);
        KEEL_CHECK_EQ(Plan::alive, 2);

        KEEL_CHECK_EQ(handoff.reclaim(), 1u); // audio finished generation - 1 already
        KEEL_CHECK_EQ(Plan::alive, 1);

        KEEL_CHECK(handoff.publish(std::make_unique<Plan>(4)) == nullptr);
        generation = generations.advance();
        active = handoff.adopt(generation);
        KEEL_CHECK_EQ(active->id, 4);
        KEEL_CHECK_EQ(handoff.reclaim(), 0u); // audio has not finished generation - 1 yet
        generations.finish(audio, generation);
        KEEL_CHECK_EQ(handoff.reclaim(), 1u);
        KEEL_CHECK_EQ(handoff.adoptions(), 3u);
        KEEL_CHECK_EQ(Plan::alive, 1);
    } // destructor drains the active plan
    KEEL_CHECK_EQ(Plan::alive, 0);
    generations.detach(audio);
}

KEEL_TEST(handoff_skips_adoption_when_retire_lane_is_full) {
    const NonRealtime nrt;
    Plan::alive = 0;
    GenerationSet generations;
    const int32_t audio = generations.attach();
    KEEL_REQUIRE(audio >= 0);
    {
        Handoff<Plan> handoff(nrt, generations, 2);
        KEEL_CHECK(handoff.publish(std::make_unique<Plan>(1)) == nullptr);
        KEEL_CHECK_EQ(handoff.adopt(generations.advance())->id, 1);
        KEEL_CHECK(handoff.publish(std::make_unique<Plan>(2)) == nullptr);
        KEEL_CHECK_EQ(handoff.adopt(generations.advance())->id, 2);
        KEEL_CHECK(handoff.publish(std::make_unique<Plan>(3)) == nullptr);
        KEEL_CHECK_EQ(handoff.adopt(generations.advance())->id, 3);
        KEEL_CHECK_EQ(handoff.retiredCount(), 2u); // lane full (capacity 2)

        KEEL_CHECK(handoff.publish(std::make_unique<Plan>(4)) == nullptr);
        const uint64_t generation = generations.advance();
        KEEL_CHECK_EQ(handoff.adopt(generation)->id, 3); // skipped, retried next block
        KEEL_CHECK_EQ(handoff.skippedAdoptions(), 1u);
        KEEL_CHECK(handoff.hasPending());

        generations.finish(audio, generation);
        KEEL_CHECK_EQ(handoff.reclaim(), 2u);
        KEEL_CHECK_EQ(handoff.adopt(generations.advance())->id, 4);
        KEEL_CHECK_EQ(Plan::alive, 2);
    }
    KEEL_CHECK_EQ(Plan::alive, 0);
    generations.detach(audio);
}

KEEL_TEST(handoff_adopt_is_realtime_safe) {
    const NonRealtime nrt;
    GenerationSet generations;
    Handoff<Plan> handoff(nrt, generations, 4);
    KEEL_CHECK(handoff.publish(std::make_unique<Plan>(7)) == nullptr);
    Plan* adopted = nullptr;
    KEEL_CHECK_REALTIME_SAFE("Handoff adopt", [&]() noexcept { adopted = handoff.adopt(generations.advance()); });
    KEEL_REQUIRE(adopted != nullptr);
    KEEL_CHECK_EQ(adopted->id, 7);
}

KEEL_TEST(shared_ref_counts_and_releases) {
    const NonRealtime nrt;
    Table::alive = 0;
    {
        SharedRef<Table> first = SharedRef<Table>::make(nrt, 0.5f);
        KEEL_REQUIRE(static_cast<bool>(first));
        KEEL_CHECK_EQ(first.useCount(), 1u);
        KEEL_CHECK_EQ(first->gain, 0.5f);
        SharedRef<Table> second = first;
        KEEL_CHECK_EQ(first.useCount(), 2u);
        KEEL_CHECK(first.get() == second.get());
        SharedRef<Table> third = std::move(second);
        KEEL_CHECK_EQ(third.useCount(), 2u);
        KEEL_CHECK(!static_cast<bool>(second)); // NOLINT(bugprone-use-after-move)
        first.reset();
        KEEL_CHECK_EQ(third.useCount(), 1u);
        KEEL_CHECK_EQ(Table::alive, 1);
        Table* borrowed = third.get();
        float gain = 0.0f;
        KEEL_CHECK_REALTIME_SAFE("SharedRef borrow", [&]() noexcept { gain = borrowed->gain; });
        KEEL_CHECK_EQ(gain, 0.5f);
    }
    KEEL_CHECK_EQ(Table::alive, 0);
}

KEEL_TEST(atomic_value_round_trip) {
    AtomicValue<float> gain(0.25f);
    KEEL_CHECK_EQ(gain.load(), 0.25f);
    gain.store(0.75f);
    KEEL_CHECK_EQ(gain.loadRelaxed(), 0.75f);
    KEEL_CHECK_EQ(gain.exchange(1.0f), 0.75f);
    KEEL_CHECK_EQ(gain.load(), 1.0f);
    AtomicValue<double> value;
    KEEL_CHECK_EQ(value.load(), 0.0);
}
