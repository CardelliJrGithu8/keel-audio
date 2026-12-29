// Block plans: how a render is cut into process() calls.

#include <keel/render/block_plan.hpp>
#include <keel/testing/test.hpp>

#include <string>
#include <vector>

using namespace keel;
using keel::render::BlockPlan;
using keel::render::BlockSequence;
using keel::render::Frames;

namespace {

std::vector<Frames> cut(const BlockPlan& plan, std::int64_t total) {
    BlockSequence sequence(plan);
    std::vector<Frames> sizes;
    std::int64_t remaining = total;
    int guard = 0;
    while (remaining > 0 && guard++ < 100000) {
        const Frames n = sequence.next(remaining);
        sizes.push_back(n);
        remaining -= n;
    }
    return sizes;
}

} // namespace

KEEL_TEST(render_fixed_plans_cut_evenly_with_a_short_last_block) {
    const std::vector<Frames> sizes = cut(BlockPlan::fixed(300), 1000);
    KEEL_REQUIRE_EQ(sizes.size(), 4u);
    KEEL_CHECK_EQ(sizes[0], 300u);
    KEEL_CHECK_EQ(sizes[3], 100u);
    BlockSequence exhausted(BlockPlan::fixed(64));
    KEEL_CHECK_EQ(exhausted.next(0), 0u);
    KEEL_CHECK_EQ(exhausted.next(-5), 0u);
}

KEEL_TEST(render_sequence_plans_cycle_and_zero_entries_consume_nothing) {
    const std::vector<Frames> sizes = cut(BlockPlan::sequence({100, 50}), 400);
    KEEL_REQUIRE_EQ(sizes.size(), 5u);
    KEEL_CHECK_EQ(sizes[0], 100u);
    KEEL_CHECK_EQ(sizes[1], 50u);
    KEEL_CHECK_EQ(sizes[4], 100u);

    BlockSequence withZero(BlockPlan::sequence({0, 40}));
    KEEL_CHECK_EQ(withZero.next(100), 0u); // a zero-length call; frames remain
    KEEL_CHECK_EQ(withZero.next(100), 40u);
    KEEL_CHECK_EQ(withZero.next(60), 0u);
    KEEL_CHECK_EQ(withZero.next(60), 40u);
    withZero.reset();
    KEEL_CHECK_EQ(withZero.next(100), 0u);
}

KEEL_TEST(render_random_plans_stay_in_range_and_repeat_per_seed) {
    const std::vector<Frames> a = cut(BlockPlan::random(8, 100, 7), 5000);
    const std::vector<Frames> b = cut(BlockPlan::random(8, 100, 7), 5000);
    const std::vector<Frames> c = cut(BlockPlan::random(8, 100, 8), 5000);
    KEEL_CHECK(a == b);
    KEEL_CHECK(a != c);
    bool inRange = true;
    std::int64_t sum = 0;
    for (const Frames n : a) {
        sum += n;
        if (n < 1 || n > 100) {
            inRange = false;
        }
    }
    KEEL_CHECK(inRange);
    KEEL_CHECK_EQ(sum, 5000);
}

KEEL_TEST(render_pathological_plans_alternate_one_frame_and_the_maximum) {
    const std::vector<Frames> sizes = cut(BlockPlan::pathological(64), 200);
    KEEL_REQUIRE(sizes.size() >= 4);
    KEEL_CHECK_EQ(sizes[0], 1u);
    KEEL_CHECK_EQ(sizes[1], 64u);
    KEEL_CHECK_EQ(sizes[2], 1u);
    KEEL_CHECK_EQ(sizes[3], 64u);
}

KEEL_TEST(render_plans_validate_against_the_maximum_block) {
    std::string error;
    KEEL_CHECK(BlockPlan::fixed(512).validate(512, error));
    KEEL_CHECK_FALSE(BlockPlan::fixed(600).validate(512, error));
    KEEL_CHECK(!error.empty());
    KEEL_CHECK_FALSE(BlockPlan::fixed(0).validate(512, error));
    KEEL_CHECK(BlockPlan::sequence({0, 512, 0}).validate(512, error));
    KEEL_CHECK_FALSE(BlockPlan::sequence({0, 0}).validate(512, error));
    KEEL_CHECK_FALSE(BlockPlan::sequence({}).validate(512, error));
    KEEL_CHECK_FALSE(BlockPlan::sequence({513}).validate(512, error));
    KEEL_CHECK(BlockPlan::random(1, 512).validate(512, error));
    KEEL_CHECK_FALSE(BlockPlan::random(100, 50).validate(512, error));
    KEEL_CHECK_FALSE(BlockPlan::random(1, 513).validate(512, error));
    KEEL_CHECK(BlockPlan::pathological(512).validate(512, error));
    KEEL_CHECK_FALSE(BlockPlan::pathological(513).validate(512, error));
    KEEL_CHECK(BlockPlan::fixed(300).describe().find("fixed") == 0);
    KEEL_CHECK(BlockPlan::random(1, 2).describe().find("random") == 0);
}
