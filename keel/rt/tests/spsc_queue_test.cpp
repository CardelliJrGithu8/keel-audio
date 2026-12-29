#include <keel/base/thread.hpp>
#include <keel/rt/spsc_queue.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <atomic>
#include <memory>

using namespace keel;
using namespace keel::base;
using namespace keel::rt;

namespace {

struct ProducerState {
    SpscQueue<uint32_t>* queue;
    uint32_t count;
    std::atomic<uint64_t> retries{0};
};

void producerEntry(void* context) noexcept {
    auto* state = static_cast<ProducerState*>(context);
    for (uint32_t i = 0; i < state->count; ++i) {
        while (!state->queue->push(i)) {
            state->retries.fetch_add(1, std::memory_order_relaxed);
            yieldThread();
        }
    }
}

} // namespace

KEEL_TEST(spsc_queue_single_thread_semantics) {
    const NonRealtime nrt;
    SpscQueue<int> queue(nrt, 3); // rounds up to 4
    KEEL_REQUIRE(queue.valid());
    KEEL_CHECK_EQ(queue.capacity(), 4u);
    KEEL_CHECK(queue.empty());
    KEEL_CHECK(queue.push(1));
    KEEL_CHECK(queue.push(2));
    KEEL_CHECK(queue.push(3));
    KEEL_CHECK(queue.push(4));
    KEEL_CHECK(!queue.push(5)); // full
    KEEL_CHECK(queue.full());
    KEEL_CHECK_EQ(queue.size(), 4u);

    int value = 0;
    KEEL_CHECK(queue.pop(value));
    KEEL_CHECK_EQ(value, 1);
    const int* head = queue.peek();
    KEEL_REQUIRE(head != nullptr);
    KEEL_CHECK_EQ(*head, 2);
    queue.discard();
    KEEL_CHECK(queue.pop(value));
    KEEL_CHECK_EQ(value, 3);
    KEEL_CHECK(queue.push(6)); // wraps around
    KEEL_CHECK(queue.pop(value));
    KEEL_CHECK_EQ(value, 4);
    KEEL_CHECK(queue.pop(value));
    KEEL_CHECK_EQ(value, 6);
    KEEL_CHECK(!queue.pop(value));
    KEEL_CHECK(queue.empty());
}

KEEL_TEST(spsc_queue_default_constructed_is_empty_and_rejects) {
    SpscQueue<int> queue;
    int value = 0;
    KEEL_CHECK(!queue.valid());
    KEEL_CHECK(!queue.push(1));
    KEEL_CHECK(!queue.pop(value));
    KEEL_CHECK_EQ(queue.capacity(), 0u);
}

KEEL_TEST(spsc_queue_moves_elements_and_destroys_remaining) {
    const NonRealtime nrt;
    auto counter = std::make_shared<int>(0);
    {
        SpscQueue<std::shared_ptr<int>> queue(nrt, 4);
        KEEL_CHECK(queue.push(counter));
        KEEL_CHECK(queue.push(counter));
        KEEL_CHECK_EQ(counter.use_count(), 3l);
        std::shared_ptr<int> out;
        KEEL_CHECK(queue.pop(out));
        KEEL_CHECK_EQ(counter.use_count(), 3l); // moved into out
        out.reset();
        KEEL_CHECK_EQ(counter.use_count(), 2l);
        SpscQueue<std::shared_ptr<int>> moved = std::move(queue);
        KEEL_CHECK_EQ(moved.size(), 1u);
    } // the remaining element is destroyed with the queue
    KEEL_CHECK_EQ(counter.use_count(), 1l);
}

KEEL_TEST(spsc_queue_push_pop_are_realtime_safe) {
    const NonRealtime nrt;
    SpscQueue<float> queue(nrt, 64);
    float out = 0.0f;
    KEEL_CHECK_REALTIME_SAFE("SpscQueue push/pop", [&]() noexcept {
        for (int i = 0; i < 1000; ++i) {
            static_cast<void>(queue.push(static_cast<float>(i)));
            static_cast<void>(queue.pop(out));
        }
    });
    KEEL_CHECK_EQ(out, 999.0f);
}

KEEL_TEST(spsc_queue_cross_thread_ordering) {
    const NonRealtime nrt;
    SpscQueue<uint32_t> queue(nrt, 256);
    ProducerState state{&queue, 200000};
    Thread producer;
    KEEL_REQUIRE(producer.start(nrt, "keel-spsc-producer", &producerEntry, &state).ok());

    uint32_t expected = 0;
    uint32_t misordered = 0;
    uint32_t value = 0;
    while (expected < state.count) {
        if (queue.pop(value)) {
            if (value != expected) {
                ++misordered;
            }
            ++expected;
        } else {
            yieldThread();
        }
    }
    producer.join(nrt);
    KEEL_CHECK_EQ(misordered, 0u);
    KEEL_CHECK(queue.empty());
}
