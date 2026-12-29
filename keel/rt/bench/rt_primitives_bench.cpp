// Realtime primitive benchmarks: single-thread costs of the communication and scope primitives.

#include <keel/bench/bench.hpp>
#include <keel/rt/handoff.hpp>
#include <keel/rt/inbox.hpp>
#include <keel/rt/mailbox.hpp>
#include <keel/rt/scope.hpp>
#include <keel/rt/spsc_queue.hpp>

#include <memory>

using namespace keel;
using namespace keel::rt;

namespace {

struct Message {
    uint32_t id;
    float value;
};

} // namespace

KEEL_BENCH(rt_spsc_queue_push_pop) {
    const NonRealtime nrt;
    SpscQueue<Message> queue(nrt, 256);
    Message out{};
    state.setItems(1);
    state.measure([&]() noexcept {
        static_cast<void>(queue.push(Message{1, 0.5f}));
        static_cast<void>(queue.pop(out));
        bench::doNotOptimize(out);
    });
}

KEEL_BENCH(rt_spsc_queue_burst_64) {
    const NonRealtime nrt;
    SpscQueue<Message> queue(nrt, 256);
    Message out{};
    state.setItems(64);
    state.measure([&]() noexcept {
        for (uint32_t i = 0; i < 64; ++i) {
            static_cast<void>(queue.push(Message{i, 0.5f}));
        }
        for (uint32_t i = 0; i < 64; ++i) {
            static_cast<void>(queue.pop(out));
        }
        bench::doNotOptimize(out);
    });
}

KEEL_BENCH(rt_inbox_push_drain_4_lanes) {
    const NonRealtime nrt;
    Inbox<Message> inbox(nrt, 4, 64);
    Inbox<Message>::ProducerId lanes[4];
    for (auto& lane : lanes) {
        lane = inbox.registerProducer();
    }
    uint32_t sink = 0;
    state.setItems(16);
    state.measure([&]() noexcept {
        for (uint32_t i = 0; i < 16; ++i) {
            static_cast<void>(inbox.push(lanes[i & 3], Message{i, 1.0f}));
        }
        inbox.drain([&](Message& m) noexcept { sink += m.id; });
        bench::doNotOptimize(sink);
    });
}

KEEL_BENCH(rt_mailbox_publish_read) {
    Mailbox<Message> mailbox;
    Message out{};
    state.setItems(1);
    state.measure([&]() noexcept {
        mailbox.publish(Message{7, 0.25f});
        static_cast<void>(mailbox.read(out));
        bench::doNotOptimize(out);
    });
}

KEEL_BENCH(rt_block_arena_64_allocations) {
    const NonRealtime nrt;
    BlockArena arena(nrt, 64 * 1024);
    state.setItems(64);
    state.measure([&]() noexcept {
        arena.reset();
        void* last = nullptr;
        for (uint32_t i = 0; i < 64; ++i) {
            last = arena.allocate(256, 64);
        }
        bench::doNotOptimize(last);
    });
}

KEEL_BENCH(rt_handoff_adopt_idle) {
    const NonRealtime nrt;
    GenerationSet generations;
    Handoff<Message> handoff(nrt, generations, 8);
    static_cast<void>(handoff.publish(std::make_unique<Message>(Message{1, 1.0f})));
    Message* active = nullptr;
    state.setItems(1);
    state.measure([&]() noexcept {
        active = handoff.adopt(generations.advance());
        bench::doNotOptimize(active);
    });
}

KEEL_BENCH(rt_realtime_scope_enter_exit) {
    const NonRealtime nrt;
    RealtimeThreadContext context(nrt, RealtimeThreadContext::Config{4096, 16});
    state.setItems(1);
    state.measure([&]() noexcept {
        RealtimeScope scope(context);
        bench::doNotOptimize(scope.token().threadSlot());
    });
}
