#include <keel/base/arena.hpp>
#include <keel/base/pool.hpp>
#include <keel/testing/test.hpp>

#include <atomic>
#include <cstdint>
#include <utility>

using namespace keel::base;

namespace {

std::atomic<int> gPoolReports{0};
void countPoolReport(const char*, const char*, const char*, int) noexcept KEEL_RT {
    gPoolReports.fetch_add(1, std::memory_order_relaxed);
}

struct Voice {
    static inline int alive = 0;
    int note;
    float gain;
    Voice(int n, float g) noexcept : note(n), gain(g) { ++alive; }
    ~Voice() noexcept { --alive; }
};

bool isAligned(const void* pointer, std::size_t alignment) noexcept {
    return (reinterpret_cast<std::uintptr_t>(pointer) & (alignment - 1)) == 0;
}

} // namespace

KEEL_TEST(arena_allocates_aligned_and_exhausts) {
    const NonRealtime nrt;
    Arena arena(nrt, 256);
    KEEL_REQUIRE(arena.valid());
    KEEL_CHECK_EQ(arena.capacity(), std::size_t{256});

    void* a = arena.allocate(10, 16);
    KEEL_REQUIRE(a != nullptr);
    KEEL_CHECK(isAligned(a, 16));
    void* b = arena.allocate(1, 64);
    KEEL_REQUIRE(b != nullptr);
    KEEL_CHECK(isAligned(b, 64));
    KEEL_CHECK(b > a);
    KEEL_CHECK(arena.used() >= std::size_t{65});

    void* tooBig = arena.allocate(1024, 16);
    KEEL_CHECK(tooBig == nullptr);
    KEEL_CHECK(arena.remaining() < std::size_t{256});

    arena.reset();
    KEEL_CHECK_EQ(arena.used(), std::size_t{0});
    void* again = arena.allocate(10, 16);
    KEEL_CHECK(again == a); // same storage after reset
}

KEEL_TEST(arena_array_allocation_and_move) {
    const NonRealtime nrt;
    Arena arena(nrt, 1024);
    float* samples = arena.allocateArray<float>(64, 64);
    KEEL_REQUIRE(samples != nullptr);
    KEEL_CHECK(isAligned(samples, 64));
    samples[63] = 1.0f;

    Arena moved = std::move(arena);
    KEEL_CHECK(moved.valid());
    KEEL_CHECK(!arena.valid()); // NOLINT(bugprone-use-after-move)
    KEEL_CHECK(moved.used() >= std::size_t{256});
}

KEEL_TEST(empty_arena_returns_nullptr) {
    Arena arena;
    KEEL_CHECK(!arena.valid());
    KEEL_CHECK(arena.allocate(1) == nullptr);
}

KEEL_TEST(pool_acquire_release_cycle) {
    const NonRealtime nrt;
    Voice::alive = 0;
    {
        Pool<Voice> pool(nrt, 3);
        KEEL_REQUIRE(pool.valid());
        KEEL_CHECK_EQ(pool.available(), 3u);

        Voice* first = pool.acquire(60, 0.5f);
        Voice* second = pool.acquire(62, 0.25f);
        Voice* third = pool.acquire(64, 1.0f);
        KEEL_REQUIRE(first != nullptr);
        KEEL_REQUIRE(second != nullptr);
        KEEL_REQUIRE(third != nullptr);
        KEEL_CHECK(pool.acquire(65, 0.0f) == nullptr); // exhausted
        KEEL_CHECK_EQ(Voice::alive, 3);
        KEEL_CHECK_EQ(first->note, 60);
        KEEL_CHECK(pool.owns(second));
        KEEL_CHECK(isAligned(first, alignof(Voice)));

        pool.release(second);
        KEEL_CHECK_EQ(Voice::alive, 2);
        KEEL_CHECK_EQ(pool.available(), 1u);
        Voice* reused = pool.acquire(70, 0.75f);
        KEEL_CHECK(reused == second); // slot reused
        KEEL_CHECK_EQ(reused->note, 70);

        pool.release(first);
        pool.release(reused);
        pool.release(third);
        pool.release(nullptr); // ignored
        KEEL_CHECK_EQ(pool.available(), 3u);
        KEEL_CHECK_EQ(Voice::alive, 0);
    }
    KEEL_CHECK_EQ(Voice::alive, 0);
}

KEEL_TEST(pool_a_second_release_of_the_same_object_is_refused) {
    // owns() is true of an object that was already released. A second release destroyed it again and,
    // with every slot free, wrote its index one past the free list (found by reading, 2026-11-11).
    const NonRealtime nrt;
    Voice::alive = 0;
    gPoolReports.store(0);
    setAssertHandler(&countPoolReport);
    {
        Pool<Voice> pool(nrt, 2);
        KEEL_REQUIRE(pool.valid());
        Voice* only = pool.acquire(60, 0.5f);
        KEEL_REQUIRE(only != nullptr);
        pool.release(only);
        KEEL_CHECK_EQ(pool.available(), 2u);
        KEEL_CHECK_EQ(Voice::alive, 0);
        pool.release(only); // every slot is free: this can only be a second release
        KEEL_CHECK_EQ(pool.available(), 2u);
        KEEL_CHECK_EQ(Voice::alive, 0);
        // Each slot is still handed out once.
        Voice* a = pool.acquire(1, 0.0f);
        Voice* b = pool.acquire(2, 0.0f);
        KEEL_CHECK(a != nullptr && b != nullptr && a != b);
        KEEL_CHECK(pool.acquire(3, 0.0f) == nullptr);
#if KEEL_CHECKS_ENABLED
        KEEL_CHECK_EQ(gPoolReports.load(), 1);
        // With another object still out, a checked build finds the slot in the free list.
        pool.release(a);
        pool.release(a);
        KEEL_CHECK_EQ(pool.available(), 1u);
        KEEL_CHECK_EQ(Voice::alive, 1);
        KEEL_CHECK_EQ(gPoolReports.load(), 2);
#else
        KEEL_CHECK_EQ(gPoolReports.load(), 0);
        pool.release(a);
#endif
        pool.release(b);
        KEEL_CHECK_EQ(pool.available(), 2u);
        KEEL_CHECK_EQ(Voice::alive, 0);
    }
    setAssertHandler(nullptr);
}

KEEL_TEST(pool_move_transfers_ownership) {
    const NonRealtime nrt;
    Pool<int> pool(nrt, 2);
    int* value = pool.acquire(5);
    KEEL_REQUIRE(value != nullptr);
    Pool<int> moved = std::move(pool);
    KEEL_CHECK(moved.owns(value));
    KEEL_CHECK(!pool.valid()); // NOLINT(bugprone-use-after-move)
    KEEL_CHECK_EQ(moved.inUse(), 1u);
    moved.release(value);
    KEEL_CHECK_EQ(moved.inUse(), 0u);
}
