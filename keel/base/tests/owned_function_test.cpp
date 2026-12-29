// OwnedFunction: the owning, move-only callable that a job is (docs/adr/0050-background-jobs.md,
// rule 3). What is held here: where a callable is stored, that it is constructed, moved and
// destroyed exactly as often as it should be, and that the noexcept form refuses a callable that
// could throw.

#include <keel/base/job_group.hpp>
#include <keel/base/owned_function.hpp>
#include <keel/base/rt_guard.hpp>
#include <keel/testing/test.hpp>

#include "job_test_support.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

using namespace keel::base;

namespace {

/// Counts its live copies, so that a leaked or doubly destroyed callable shows.
struct Tracked {
    static inline int live = 0;
    int value = 0;

    explicit Tracked(int v) noexcept : value(v) { ++live; }
    Tracked(const Tracked& other) noexcept : value(other.value) { ++live; }
    Tracked(Tracked&& other) noexcept : value(other.value) {
        ++live;
        other.value = -1;
    }
    Tracked& operator=(const Tracked&) = delete;
    ~Tracked() { --live; }
};

/// Small enough for the buffer, but its move may throw, so it must not be relocated in place.
struct MoveMayThrow {
    int value = 3;
    MoveMayThrow() = default;
    MoveMayThrow(const MoveMayThrow&) = default;
    MoveMayThrow(MoveMayThrow&& other) noexcept(false) : value(other.value) {}
    int operator()() const noexcept { return value; }
};

int twice(int x) noexcept { return 2 * x; }

using NoexceptJob = decltype([](JobContext&) noexcept {});
using ThrowingJob = decltype([](JobContext&) {});

// The noexcept form refuses a callable that is not noexcept when invoked, as a constraint, so the
// refusal is visible to the type system and not only as a failed build.
static_assert(std::is_constructible_v<MoveOnlyJob, NoexceptJob>);
static_assert(!std::is_constructible_v<MoveOnlyJob, ThrowingJob>);
static_assert(std::is_constructible_v<OwnedFunction<void(JobContext&)>, ThrowingJob>);
static_assert(!std::is_copy_constructible_v<MoveOnlyJob>);
static_assert(std::is_nothrow_move_constructible_v<MoveOnlyJob>);

} // namespace

KEEL_TEST(owned_function_keeps_small_callables_inline_and_moves_large_ones_to_the_heap) {
    int base = 5;
    OwnedFunction<int(int) noexcept> small = [base](int x) noexcept { return base + x; };
    KEEL_REQUIRE(static_cast<bool>(small));
    KEEL_CHECK(small.isInline());
    KEEL_CHECK_EQ(small(3), 8);

    std::array<int64_t, 16> values{}; // 128 bytes of capture: more than the 48-byte buffer
    values[15] = 40;
    const uint64_t allocationsBefore = guard::allocationCount();
    OwnedFunction<int64_t(int64_t) noexcept> big = [values](int64_t x) noexcept { return values[15] + x; };
    const uint64_t allocationsAfterBuild = guard::allocationCount();
    KEEL_REQUIRE(static_cast<bool>(big));
    KEEL_CHECK_FALSE(big.isInline());
    KEEL_CHECK_EQ(big(2), int64_t{42});

    // Moving never allocates, however the callable is stored, and leaves the source empty.
    OwnedFunction<int(int) noexcept> movedSmall = std::move(small);
    OwnedFunction<int64_t(int64_t) noexcept> movedBig = std::move(big);
    KEEL_CHECK_EQ(guard::allocationCount(), allocationsAfterBuild);
    if (guard::isCompiledIn()) {
        // The interposition counts only in Guarded builds: the large capture cost exactly one.
        KEEL_CHECK_EQ(allocationsAfterBuild - allocationsBefore, uint64_t{1});
    }
    KEEL_CHECK_FALSE(static_cast<bool>(small)); // NOLINT(bugprone-use-after-move): the point of the check
    KEEL_CHECK_FALSE(static_cast<bool>(big));   // NOLINT(bugprone-use-after-move)
    KEEL_CHECK_EQ(movedSmall(1), 6);
    KEEL_CHECK_EQ(movedBig(0), int64_t{40});

    OwnedFunction<int() noexcept> careful = MoveMayThrow{};
    KEEL_CHECK_FALSE(careful.isInline());
    KEEL_CHECK_EQ(careful(), 3);
}

KEEL_TEST(owned_function_moves_and_destroys_its_callable_exactly_once) {
    Tracked::live = 0;
    {
        // Inline: built from a temporary lambda, moved twice, then reset.
        OwnedFunction<int() noexcept> first = [held = Tracked(7)]() noexcept { return held.value; };
        KEEL_CHECK_EQ(Tracked::live, 1);
        OwnedFunction<int() noexcept> second = std::move(first);
        OwnedFunction<int() noexcept> third;
        third = std::move(second);
        KEEL_CHECK_EQ(Tracked::live, 1);
        KEEL_CHECK_EQ(third(), 7);
        third.reset();
        KEEL_CHECK_EQ(Tracked::live, 0);
        KEEL_CHECK_FALSE(static_cast<bool>(third));

        // On the heap: the same, and a move-assignment onto a full one destroys what it held.
        std::array<char, 64> padding{};
        OwnedFunction<int() noexcept> heavy = [held = Tracked(9), padding]() noexcept {
            return held.value + padding[0];
        };
        KEEL_CHECK_FALSE(heavy.isInline());
        OwnedFunction<int() noexcept> other = [held = Tracked(1)]() noexcept { return held.value; };
        KEEL_CHECK_EQ(Tracked::live, 2);
        other = std::move(heavy);
        KEEL_CHECK_EQ(Tracked::live, 1);
        KEEL_CHECK_EQ(other(), 9);
    }
    KEEL_CHECK_EQ(Tracked::live, 0); // the last one went with its OwnedFunction
}

KEEL_TEST(owned_function_forwards_arguments_holds_move_only_captures_and_reports_an_empty_call) {
    OwnedFunction<void(int&, int) noexcept> add = [](int& target, int amount) noexcept { target += amount; };
    int total = 1;
    add(total, 4);
    KEEL_CHECK_EQ(total, 5);

    // A move-only capture, which std::function cannot hold.
    auto owned = std::make_unique<int>(11);
    OwnedFunction<int() noexcept> reader = [pointer = std::move(owned)]() noexcept { return *pointer; };
    KEEL_CHECK_EQ(reader(), 11);

    OwnedFunction<int(int) noexcept> doubling = &twice;
    KEEL_CHECK_EQ(doubling(21), 42);

    reader = nullptr;
    KEEL_CHECK_FALSE(static_cast<bool>(reader));
    {
        // Calling an empty one is a precondition violation: reported in checked builds, and a
        // default value comes back instead of a jump through a null pointer.
        jobtest::ReportRecorder reports;
        KEEL_CHECK_EQ(reader(), 0);
        KEEL_CHECK_EQ(reports.reports(), KEEL_CHECKS_ENABLED ? 1u : 0u);
    }
}
