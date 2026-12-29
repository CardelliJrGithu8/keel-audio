#include <keel/base/bounded_vector.hpp>
#include <keel/testing/test.hpp>

#include <utility>

using namespace keel::base;

namespace {

struct Tracked {
    static inline int alive = 0;
    int value;
    explicit Tracked(int v) noexcept : value(v) { ++alive; }
    Tracked(const Tracked& other) noexcept : value(other.value) { ++alive; }
    Tracked(Tracked&& other) noexcept : value(other.value) { ++alive; }
    Tracked& operator=(const Tracked&) noexcept = default;
    Tracked& operator=(Tracked&&) noexcept = default;
    ~Tracked() noexcept { --alive; }
};

} // namespace

KEEL_TEST(bounded_vector_respects_capacity) {
    const NonRealtime nrt;
    BoundedVector<int> vector(nrt, 3);
    KEEL_REQUIRE(vector.valid());
    KEEL_CHECK_EQ(vector.capacity(), 3u);
    KEEL_CHECK(vector.pushBack(1));
    KEEL_CHECK(vector.pushBack(2));
    KEEL_CHECK(vector.pushBack(3));
    KEEL_CHECK(!vector.pushBack(4));
    KEEL_CHECK(vector.full());
    KEEL_CHECK_EQ(vector[2], 3);
    vector.eraseUnordered(0);
    KEEL_CHECK_EQ(vector.size(), 2u);
    KEEL_CHECK_EQ(vector[0], 3);
}

KEEL_TEST(bounded_vector_default_is_empty_and_invalid) {
    BoundedVector<int> vector;
    KEEL_CHECK(!vector.valid());
    KEEL_CHECK_EQ(vector.capacity(), 0u);
    KEEL_CHECK(!vector.pushBack(1));
    KEEL_CHECK(vector.empty());
}

KEEL_TEST(bounded_vector_destroys_and_moves) {
    const NonRealtime nrt;
    Tracked::alive = 0;
    {
        BoundedVector<Tracked> vector(nrt, 4);
        KEEL_CHECK(vector.emplaceBack(1) != nullptr);
        KEEL_CHECK(vector.emplaceBack(2) != nullptr);
        KEEL_CHECK_EQ(Tracked::alive, 2);

        BoundedVector<Tracked> moved = std::move(vector);
        KEEL_CHECK_EQ(moved.size(), 2u);
        KEEL_CHECK_EQ(moved[1].value, 2);
        KEEL_CHECK(!vector.valid()); // NOLINT(bugprone-use-after-move)
        KEEL_CHECK_EQ(Tracked::alive, 2);

        KEEL_CHECK(moved.resize(1));
        KEEL_CHECK_EQ(Tracked::alive, 1);
    }
    KEEL_CHECK_EQ(Tracked::alive, 0);
}
