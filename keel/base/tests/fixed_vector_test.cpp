#include <keel/base/fixed_vector.hpp>
#include <keel/testing/test.hpp>

#include <bit>
#include <cstdint>
#include <string>
#include <utility>

using namespace keel::base;

namespace {

struct Counted {
    static inline int alive = 0;
    int value;
    explicit Counted(int v) noexcept : value(v) { ++alive; }
    Counted(const Counted& other) noexcept : value(other.value) { ++alive; }
    Counted(Counted&& other) noexcept : value(other.value) { ++alive; }
    Counted& operator=(const Counted&) noexcept = default;
    Counted& operator=(Counted&&) noexcept = default;
    ~Counted() noexcept { --alive; }
};

} // namespace

KEEL_TEST(fixed_vector_push_pop_and_capacity) {
    FixedVector<int, 4> vector;
    KEEL_CHECK(vector.empty());
    KEEL_CHECK_EQ(vector.capacity(), 4u);
    KEEL_CHECK(vector.pushBack(1));
    KEEL_CHECK(vector.pushBack(2));
    KEEL_CHECK(vector.pushBack(3));
    KEEL_CHECK(vector.pushBack(4));
    KEEL_CHECK(vector.full());
    KEEL_CHECK(!vector.pushBack(5)); // full: rejected, not grown
    KEEL_CHECK_EQ(vector.size(), 4u);
    KEEL_CHECK_EQ(vector[0], 1);
    KEEL_CHECK_EQ(vector.back(), 4);
    vector.popBack();
    KEEL_CHECK_EQ(vector.size(), 3u);
    KEEL_CHECK_EQ(vector.back(), 3);
    int sum = 0;
    for (const int value : vector) {
        sum += value;
    }
    KEEL_CHECK_EQ(sum, 6);
}

KEEL_TEST(fixed_vector_emplace_and_initializer_list) {
    FixedVector<std::string, 3> strings{"a", "bb"};
    KEEL_CHECK_EQ(strings.size(), 2u);
    std::string* third = strings.emplaceBack(3, 'c');
    KEEL_REQUIRE(third != nullptr);
    KEEL_CHECK_EQ(*third, std::string("ccc"));
    KEEL_CHECK(strings.emplaceBack("overflow") == nullptr);
}

KEEL_TEST(fixed_vector_destroys_elements) {
    Counted::alive = 0;
    {
        FixedVector<Counted, 8> vector;
        for (int i = 0; i < 5; ++i) {
            KEEL_CHECK(vector.emplaceBack(i) != nullptr);
        }
        KEEL_CHECK_EQ(Counted::alive, 5);
        vector.popBack();
        KEEL_CHECK_EQ(Counted::alive, 4);
        vector.eraseUnordered(0);
        KEEL_CHECK_EQ(Counted::alive, 3);
        KEEL_CHECK_EQ(vector[0].value, 3); // last element moved into slot 0
        vector.erase(0);
        KEEL_CHECK_EQ(Counted::alive, 2);
        KEEL_CHECK_EQ(vector[0].value, 1);
        KEEL_CHECK_EQ(vector[1].value, 2);
        vector.clear();
        KEEL_CHECK_EQ(Counted::alive, 0);
    }
    KEEL_CHECK_EQ(Counted::alive, 0);
}

KEEL_TEST(fixed_vector_copy_and_move) {
    Counted::alive = 0;
    FixedVector<Counted, 4> source;
    KEEL_CHECK(source.emplaceBack(10) != nullptr);
    KEEL_CHECK(source.emplaceBack(20) != nullptr);

    FixedVector<Counted, 4> copy = source;
    KEEL_CHECK_EQ(copy.size(), 2u);
    KEEL_CHECK_EQ(copy[1].value, 20);
    KEEL_CHECK_EQ(Counted::alive, 4);

    FixedVector<Counted, 4> moved = std::move(source);
    KEEL_CHECK_EQ(moved.size(), 2u);
    KEEL_CHECK(source.empty()); // NOLINT(bugprone-use-after-move): cleared by design
    KEEL_CHECK_EQ(Counted::alive, 4);

    copy = moved;
    KEEL_CHECK_EQ(copy.size(), 2u);
    moved = std::move(copy);
    KEEL_CHECK_EQ(moved.size(), 2u);
    KEEL_CHECK(copy.empty()); // NOLINT(bugprone-use-after-move)
}

KEEL_TEST(fixed_vector_copy_assignment_of_trivially_copyable_elements_takes_the_source_whole) {
    // The trivially copyable path (2026-10-03: one loop, no pushBack) into a longer, a shorter and an
    // empty vector, and onto itself; each must end as the source, bit for bit, at the source's size.
    FixedVector<float, 8> longer{1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f};
    FixedVector<float, 8> shorter{-0.0f};
    FixedVector<float, 8> empty;
    const FixedVector<float, 8> source{0.5f, -0.0f, 1.0e-38f, 3.25f};
    for (FixedVector<float, 8>* target : {&longer, &shorter, &empty}) {
        *target = source;
        KEEL_REQUIRE_EQ(target->size(), source.size());
        for (std::uint32_t i = 0; i < source.size(); ++i) {
            KEEL_CHECK(std::bit_cast<std::uint32_t>((*target)[i]) == std::bit_cast<std::uint32_t>(source[i]));
        }
    }
    FixedVector<float, 8>& self = longer;
    longer = self;
    KEEL_CHECK_EQ(longer.size(), 4u);
    KEEL_CHECK_EQ(longer[3], 3.25f);
    const FixedVector<float, 8> none{};
    longer = none;
    KEEL_CHECK(longer.empty());
    KEEL_CHECK(longer.pushBack(7.0f)); // and it goes on from the size it was given
    KEEL_CHECK_EQ(longer.size(), 1u);
}

KEEL_TEST(fixed_vector_resize_within_capacity) {
    FixedVector<int, 6> vector;
    KEEL_CHECK(vector.resize(4));
    KEEL_CHECK_EQ(vector.size(), 4u);
    KEEL_CHECK_EQ(vector[3], 0);
    KEEL_CHECK(!vector.resize(7));
    KEEL_CHECK_EQ(vector.size(), 4u);
    KEEL_CHECK(vector.resize(1));
    KEEL_CHECK_EQ(vector.size(), 1u);
}
